#include "flush.h"
#include "varint.h"
#include "trl_map.h"
#include <fstream>
#include <algorithm>
#include <vector>
#include <fcntl.h>
#include <unistd.h>
#include <cstdlib>
#include <cstring>
#include <memory>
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

namespace {

// ─── AsyncPageWriter: decouple SSTable page writes from the CPU producing them ─
//
// WHY. A flush thread alternated heavy CPU (record serialization, prefix
// compression, TRLMap inserts — PutHashBatchSection alone is ~23% of load
// cycles and runs HERE) with a BLOCKING O_DIRECT write(). So each thread was
// either computing or waiting on the device, never both, and the device saw a
// low average queue depth. Measured against a ceiling taken at this exact shape
// (20 x 64KB O_DIRECT writers to separate files + 4 x 1MB sequential readers =
// 366 MB/s write + 400 MB/s read = 766 MB/s total):
//     load phase : 289 write + 40 read = 329 MB/s  (43% of the device)
//     churn phase: 198 write + 114 read = 312 MB/s (41%)
// with CPU simultaneously at only ~68% (5.4 of 8 cores). NEITHER resource
// saturated — the classic signature of being latency-bound on serialized
// compute-then-write rather than bandwidth-bound.
//
// HOW. One writer thread per flush drains a FIFO of filled buffers while the
// flush thread fills the next from a small pool. Ordering is preserved because
// there is a single consumer taking work FIFO — load-bearing, since these are
// sequential appends and the SSTable's page order defines its fence pointers.
// Buffers are zeroed by the writer before returning them to the pool, which
// also moves the per-page memset off the produce path.
//
// DURABILITY. Drain() must be called before any fsync, before closing an fd at
// an SSTable rollover, and before the final metadata is published: it blocks
// until every queued write has completed and returns the first errno seen, so
// no page can still be in flight when the run is declared durable.
class AsyncPageWriter {
public:
    AsyncPageWriter(size_t buf_size, int nbuf) : buf_size_(buf_size) {
        for (int i = 0; i < nbuf; ++i) {
            void* p = nullptr;
            if (posix_memalign(&p, 4096, buf_size) != 0) { alloc_failed_ = true; return; }
            std::memset(p, 0, buf_size);
            owned_.push_back(static_cast<uint8_t*>(p));
            free_.push_back(static_cast<uint8_t*>(p));
        }
        thread_ = std::thread([this] { Run(); });
    }
    ~AsyncPageWriter() {
        {
            std::lock_guard<std::mutex> l(m_);
            stop_ = true;
        }
        cv_work_.notify_all();
        if (thread_.joinable()) thread_.join();
        for (uint8_t* p : owned_) free(p);
    }
    AsyncPageWriter(const AsyncPageWriter&) = delete;
    AsyncPageWriter& operator=(const AsyncPageWriter&) = delete;

    bool alloc_failed() const { return alloc_failed_; }

    // A zeroed, 4096-aligned buffer to fill. Blocks only when every buffer is
    // still in flight — i.e. only when the device is genuinely behind.
    uint8_t* Acquire() {
        std::unique_lock<std::mutex> l(m_);
        cv_free_.wait(l, [this] { return !free_.empty(); });
        uint8_t* p = free_.back();
        free_.pop_back();
        return p;
    }
    // Hand a filled buffer over. nbytes must be a multiple of 4096 (O_DIRECT).
    void Submit(int fd, uint8_t* buf, size_t nbytes) {
        {
            std::lock_guard<std::mutex> l(m_);
            queue_.push_back(Item{fd, buf, nbytes});
            ++inflight_;
        }
        cv_work_.notify_one();
    }
    // Block until all queued writes finished; returns first errno, 0 if clean.
    int Drain() {
        std::unique_lock<std::mutex> l(m_);
        cv_done_.wait(l, [this] { return inflight_ == 0; });
        return err_;
    }

private:
    struct Item { int fd; uint8_t* buf; size_t n; };
    void Run() {
        for (;;) {
            Item it{};
            {
                std::unique_lock<std::mutex> l(m_);
                cv_work_.wait(l, [this] { return !queue_.empty() || stop_; });
                if (queue_.empty()) return;  // stop_ and nothing left
                it = queue_.front();
                queue_.pop_front();
            }
            int e = 0;
            size_t off = 0;
            while (off < it.n) {
                ssize_t w = write(it.fd, it.buf + off, it.n - off);
                if (w < 0) { e = errno ? errno : EIO; break; }
                off += static_cast<size_t>(w);
            }
            std::memset(it.buf, 0, buf_size_);
            {
                std::lock_guard<std::mutex> l(m_);
                if (e && !err_) err_ = e;
                free_.push_back(it.buf);
                --inflight_;
            }
            cv_free_.notify_one();
            cv_done_.notify_all();
        }
    }

    size_t buf_size_;
    std::vector<uint8_t*> owned_;
    std::vector<uint8_t*> free_;
    std::deque<Item> queue_;
    std::mutex m_;
    std::condition_variable cv_work_, cv_free_, cv_done_;
    std::thread thread_;
    int inflight_ = 0;
    int err_ = 0;
    bool stop_ = false;
    bool alloc_failed_ = false;
};

// Pool depth: 4 x 64KB = 256KB per flush thread (constant, ~5MB at 20 threads).
// Enough for the device to always have work queued while the producer computes.
constexpr int kAsyncWriteBuffers = 4;

}  // namespace

namespace axiom {

std::optional<BucketMetadata> FlushMemtables(const std::vector<Memtable*>& memtables,
    const std::string& bucket_id,
    const std::string& data_directory,
    size_t pages_before_flush,
    size_t chunk_num_pages,
    int zstd_compression_level,
    TRLMap* trl_map,
    std::error_code& error) {

    error.clear(); // Initialize to success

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
    using RecordIterator = std::vector<MemtableRecord>::const_iterator;
    std::vector<std::vector<MemtableRecord>> snapshots;
    snapshots.reserve(memtables.size());
    for (const Memtable* memtable : memtables) {
        snapshots.push_back(memtable->SnapshotSorted());
    }

    std::vector<RecordIterator> iterators;
    std::vector<RecordIterator> end_iterators;
    for (const auto& snap : snapshots) {
        iterators.push_back(snap.begin());
        end_iterators.push_back(snap.end());
    }

    uint64_t sstable_id = 0;
    std::ostringstream sstable_name;
    sstable_name << data_directory << "/" << bucket_id << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id << ".sst";
    std::string sstable_file_path = sstable_name.str();

    int sstable_fd = open(sstable_file_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_DIRECT, 0644);
    if (sstable_fd < 0) {
        error = std::error_code(errno, std::system_category()); // Failed to open SSTable file
        return std::nullopt;
    }

    // Open bmeta file for fence entries (append mode)
    int bmeta_fd = open(bmeta_file_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (bmeta_fd < 0) {
        error = std::error_code(errno, std::system_category()); // Failed to open bmeta file
        close(sstable_fd);
        return std::nullopt;
    }

    // Open csmeta file for inter-chunk separators (append mode)
    int csmeta_fd = open(csmeta_file_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (csmeta_fd < 0) {
        error = std::error_code(errno, std::system_category()); // Failed to open csmeta file
        close(sstable_fd);
        close(bmeta_fd);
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
        close(sstable_fd);
        close(bmeta_fd);
        close(csmeta_fd);
        error = std::error_code(ENOMEM, std::system_category()); // Memory allocation failed
        return std::nullopt;
    }
    uint8_t* output_buffer = page_writer.Acquire();  // zeroed by the pool

    std::vector<uint8_t> ovp_acc(pages_before_flush);
    std::vector<uint8_t> output_valid_pages;

    std::vector<uint8_t> separator_acc(0); // Temporary separator accumulator for within chunks
    uint64_t num_seps = 0;
    std::vector<ChunkEntry> chunk_objects; // Chunk entries with compressed data
    std::vector<std::vector<uint8_t>> chunk_seps; // Separators between chunks
    std::vector<std::pair<uint64_t, uint64_t>> chunk_ranges; // Ranges of pages in each chunk
    uint64_t chunk_start_page = 0;
    uint64_t chunk_valid_pages = 0;  // valid pages in the CURRENT (open) chunk
    // uint64_t chunk_end_page = 0;
    std::vector<std::vector<uint8_t>> compressed_chunks; // Compressed chunks in memory
    uint64_t chunk_data_size = 0;
    uint64_t chunks_written = 0; // Track how many chunks have been written to disk

    std::vector<uint64_t> sstable_ids_created;  // Track all SSTable IDs created
    sstable_ids_created.push_back(0);  // Track initial SSTable ID
    // uint64_t last_byte_pos = 0;
    uint64_t last_byte_pos = 2;
    uint64_t pages_written = 0;
    uint64_t total_pages_written = 0;
    std::vector<uint8_t> last_prefix(0);
    std::vector<uint8_t> last_key;

    size_t log_first_k = 0;
    const char* env = std::getenv("AXIOM_FLUSH_LOG_FIRST_K");
    if (env && *env) {
        try { log_first_k = static_cast<size_t>(std::stoull(env)); } catch (...) {}
    }
    size_t num_kvs_written = 0;

    // Close the current chunk at end_page (exclusive, global page index).
    // The ONLY way a ChunkEntry is created: called at the 1024th-valid-page
    // boundary and at end-of-run, unconditionally. Zero accumulated separators
    // is a legitimate single-valid-page chunk (empty stream, valid zstd frame).
    // Invariants hold by construction: every chunk emitted exactly once with
    // its final range; inter-chunk separators = chunks - 1.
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
        chunk_data_size += chunk_objects.back().compressed_size + VarintSize(chunk_objects.back().compressed_size);
        chunk_ranges.push_back(std::make_pair(chunk_objects.back().start_page_index,
                                              chunk_objects.back().end_page_index));
        compressed_chunks.push_back(std::vector<uint8_t>(chunk_objects.back().compressed_data.begin(),
                                                         chunk_objects.back().compressed_data.end()));
        chunk_start_page = end_page;
        separator_acc.clear();
        num_seps = 0;
        return true;
    };

    std::vector<uint8_t> kv_buf_res;
    kv_buf_res.reserve(4094);
    
    // Extract bucket number from bucket_id (e.g., "bucket-5" -> 5)
    uint16_t bucket_id_uint16 = 0;
    size_t dash_pos = bucket_id.find('-');
    if (dash_pos != std::string::npos) {
        try {
            bucket_id_uint16 = static_cast<uint16_t>(std::stoull(bucket_id.substr(dash_pos + 1)));
        } catch (...) {
            error = std::make_error_code(std::errc::invalid_argument);
            close(sstable_fd);
            close(bmeta_fd);
            close(csmeta_fd);
            return std::nullopt;
        }
    } else {
        error = std::make_error_code(std::errc::invalid_argument);
        close(sstable_fd);
        close(bmeta_fd);
        close(csmeta_fd);
        return std::nullopt;
    }

    std::string current_sstable_segment_id;
    {
        std::ostringstream oss;
        oss << bucket_id << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id;
        current_sstable_segment_id = oss.str();
    }

    // Batched TRLMap inserts for the current SST segment (hashes only; drained
    // via PutHashBatch right before every TakeSstableSegment).
    std::vector<uint64_t> trl_batch;
    trl_batch.reserve(1u << 16);

    // K-way merge loop. Records are span views into the (immutable, rotated)
    // memtable arenas: min/winner scans compare in place — the only copies per
    // merged record are the final key/value handed to the writer below.
    while (true) {
        // Find the minimum key among all current iterator positions.
        int min_idx = -1;
        for (size_t i = 0; i < iterators.size(); ++i) {
            if (iterators[i] == end_iterators[i]) {
                continue; // Skip exhausted iterators
            }
            if (min_idx == -1 || MemSpanLess(iterators[i]->key, iterators[min_idx]->key)) {
                min_idx = static_cast<int>(i);
            }
        }

        // All iterators exhausted
        if (min_idx == -1) {
            break;
        }

        const MemSpan min_key = iterators[min_idx]->key;

        // Resolve duplicates: among iterators positioned at the same key, the
        // highest sequence number wins.
        int winner_idx = min_idx;
        uint64_t winner_seq = iterators[min_idx]->sequence_number;
        for (size_t i = 0; i < iterators.size(); ++i) {
            if (iterators[i] == end_iterators[i] || static_cast<int>(i) == min_idx) {
                continue;
            }
            if (iterators[i]->key == min_key &&
                iterators[i]->sequence_number > winner_seq) {
                winner_idx = static_cast<int>(i);
                winner_seq = iterators[i]->sequence_number;
            }
        }

        // Materialize the winning key and value for the writer path.
        std::vector<uint8_t> key(iterators[winner_idx]->key.data,
                                 iterators[winner_idx]->key.data + iterators[winner_idx]->key.len);
        std::vector<uint8_t> value(iterators[winner_idx]->value.data,
                                   iterators[winner_idx]->value.data + iterators[winner_idx]->value.len);
        
        // Accumulate for the batched TRLMap insert (PutHashBatch): the per-key
        // Put paid an O(chunk) tail shift per key; the batch rebuilds each
        // touched chunk once per segment. Flushed right before each
        // TakeSstableSegment so the segment bytes match the per-key behavior.
        if (trl_map != nullptr) {
            trl_batch.push_back(trl_map->HashOfKey(key.data(), key.size()));
        }

        // Use key and value for page construction
        size_t key_varint_size = VarintSize(key.size());
        size_t value_varint_size = VarintSize(value.size());
        size_t kv_size = key_varint_size + value_varint_size + key.size() + value.size();
        std::vector<uint8_t> kv_buf;
        if (kv_size > 4094) {
            kv_buf = std::vector<uint8_t>(key_varint_size + value_varint_size + key.size() + value.size());
        } else {
            // std::cout << "kv_size: " << kv_size << std::endl;
            kv_buf_res.resize(kv_size);
            kv_buf = kv_buf_res;
        }
        EncodeVarint(kv_buf.data(), key_varint_size, key.size());
        std::memcpy(kv_buf.data() + key_varint_size, key.data(), key.size());
        size_t bytes_after_key = key_varint_size + key.size();
        EncodeVarint(kv_buf.data() + bytes_after_key, value_varint_size, value.size());
        std::memcpy(kv_buf.data() + bytes_after_key + value_varint_size, value.data(), value.size());

        // kv_pairs.push_back(std::make_pair(kv_buf, pages_written + last_byte_pos/4096));
        std::vector<uint8_t> cur_prefix;
        cur_prefix.resize(2);
        size_t actual_bytes_consumed = std::min(key.size(), static_cast<size_t>(2));
        for (size_t i = 0; i < actual_bytes_consumed; ++i) {
            cur_prefix[i] = key[i];
        }
        if (ovp_acc[pages_written] == 0) {
            // if first key in page, write offset to page header
            size_t offset = last_byte_pos%4096;
            output_buffer[last_byte_pos - offset] = offset >> 8;
            output_buffer[last_byte_pos - offset + 1] = offset & 0xFF;
            
            if (!last_key.empty()) {
                // Find depth at which keys differ
                size_t diff_depth = 0;
                size_t min_len = std::min(key.size(), last_key.size());
                while (diff_depth < min_len && key[diff_depth] == last_key[diff_depth]) {
                    diff_depth++;
                }
                // Compute minimal separator: S such that last_key < S <= key
                // Separator is key[0..diff_depth] (inclusive), which is diff_depth + 1 bytes
                std::vector<uint8_t> separator(key.begin(), key.begin() + diff_depth + 1);

                if (chunk_valid_pages == chunk_num_pages) {
                    // This page begins a NEW chunk; the boundary separator IS
                    // the inter-chunk separator, by definition.
                    if (!close_current_chunk(sstable_id * 16384 + total_pages_written + pages_written)) {
                        error = std::make_error_code(std::errc::invalid_argument);
                        return std::nullopt;
                    }
                    chunk_seps.push_back(std::move(separator));
                    chunk_valid_pages = 0;
                } else {
                    // Insert separator into separator accumulator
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
        // set "valid page" flag to 1
        ovp_acc[pages_written] = 1;
        last_prefix = cur_prefix;
        last_key = key;

        if (log_first_k > 0 && num_kvs_written < log_first_k) {
            const size_t stream_pos_base = total_pages_written * buffer_size + last_byte_pos;
            const size_t key_varint_start = stream_pos_base;
            const size_t key_start = stream_pos_base + key_varint_size;
            const size_t value_varint_start = stream_pos_base + key_varint_size + key.size();
            const size_t value_start = stream_pos_base + key_varint_size + key.size() + value_varint_size;
            auto hex = [](const uint8_t* p, size_t n) {
                std::ostringstream o;
                o << std::hex << std::setfill('0');
                for (size_t i = 0; i < n; i++) o << std::setw(2) << static_cast<unsigned>(p[i]);
                return o.str();
            };
            std::cerr << "[flush] --- item index " << num_kvs_written << " ---" << std::endl;
            std::cerr << "[flush]   key_len_varint stream_pos=" << key_varint_start
                      << " in_page=" << (key_varint_start % 4096)
                      << " decoded=" << key.size() << " varint_bytes=" << key_varint_size
                      << " varint_hex=" << hex(kv_buf.data(), key_varint_size) << std::endl;
            std::cerr << "[flush]   key_start stream_pos=" << key_start
                      << " in_page=" << (key_start % 4096) << std::endl;
            std::cerr << "[flush]   value_len_varint stream_pos=" << value_varint_start
                      << " in_page=" << (value_varint_start % 4096)
                      << " decoded=" << value.size() << " varint_bytes=" << value_varint_size
                      << " varint_hex=" << hex(kv_buf.data() + bytes_after_key, value_varint_size) << std::endl;
            std::cerr << "[flush]   value_start stream_pos=" << value_start
                      << " in_page=" << (value_start % 4096) << std::endl;
            num_kvs_written++;
        }

        size_t bytes_written = 0;
        size_t bytes_to_write = kv_buf.size();
        while (bytes_written < bytes_to_write) {
            // Calculate bytes to write to the current page
            size_t rem_in_page = 4096 - (last_byte_pos % 4096);
            size_t to_copy = std::min(rem_in_page, bytes_to_write - bytes_written);
            std::memcpy(output_buffer + last_byte_pos, kv_buf.data() + bytes_written, to_copy);
            
            // Update the bytes to write and the last byte position
            bytes_written += to_copy;
            last_byte_pos += to_copy;
            
            // Update the pages written and the last byte position
            pages_written += last_byte_pos%4096 == 0;

            if (pages_written == pages_before_flush) {
                // Hand the full buffer to the writer thread and take a fresh
                // one; this blocks only if every pooled buffer is still in
                // flight. Errors surface at the next Drain() (before any fsync,
                // rollover close, or metadata publish), so a failed page can
                // never be reported durable.
                page_writer.Submit(sstable_fd, output_buffer, buffer_size);
                output_buffer = page_writer.Acquire();  // already zeroed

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
                    size_t compressed_length_varint_size = VarintSize(chunk.compressed_size);
                    
                    size_t total_chunk_entry_size = 2*sizeof(uint64_t) + 
                                                     sizeof(uint32_t) +
                                                     compressed_length_varint_size + chunk.compressed_size;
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
                    EncodeVarint(chunk_entry.data() + offset, compressed_length_varint_size, chunk.compressed_size);
                    offset += compressed_length_varint_size;
                    // Write compressed_chunk_data
                    std::memcpy(chunk_entry.data() + offset, chunk.compressed_data.data(), chunk.compressed_size);
                    
                    // Write to bmeta file
                    ssize_t bytes_written_out = write(bmeta_fd, chunk_entry.data(), chunk_entry.size());
                    if (bytes_written_out < 0) {
                        error = std::error_code(errno, std::system_category()); // Write to bmeta failed
                        close(sstable_fd);
                        close(bmeta_fd);
                        return std::nullopt;
                    }
                    if (static_cast<size_t>(bytes_written_out) != chunk_entry.size()) {
                        error = std::make_error_code(std::errc::io_error); // Incomplete write to bmeta
                        close(sstable_fd);
                        close(bmeta_fd);
                        return std::nullopt;
                    }
                    
                    chunks_written++;
                }
                
                // All queued pages must land before this file is synced+closed.
                if (int de = page_writer.Drain(); de != 0) {
                    error = std::error_code(de, std::system_category());
                    close(sstable_fd);
                    close(bmeta_fd);
                    close(csmeta_fd);
                    return std::nullopt;
                }
                // sync and close the existing sstable file
                if (fsync(sstable_fd) < 0) {
                    error = std::error_code(errno, std::system_category()); // Sync failed
                    close(sstable_fd);
                    close(bmeta_fd);
                    close(csmeta_fd);
                    return std::nullopt;
                }
                if (trl_map != nullptr) {
                    if (!trl_batch.empty()) {
                        trl_map->PutHashBatch(trl_batch.data(), trl_batch.size(),
                                              bucket_id_uint16, current_sstable_segment_id);
                        trl_batch.clear();
                    }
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
                        error = std::error_code(errno, std::system_category());
                        close(sstable_fd);
                        close(bmeta_fd);
                        close(csmeta_fd);
                        return std::nullopt;
                    }
                    if (!to_write.empty()) {
                        ssize_t n = write(trl_fd, to_write.data(), to_write.size());
                        if (n < 0 || static_cast<size_t>(n) != to_write.size()) {
                            error = (n < 0) ? std::error_code(errno, std::system_category()) : std::make_error_code(std::errc::io_error);
                            close(trl_fd);
                            close(sstable_fd);
                            close(bmeta_fd);
                            close(csmeta_fd);
                            return std::nullopt;
                        }
                    }
                    if (fsync(trl_fd) < 0) {
                        error = std::error_code(errno, std::system_category());
                        close(trl_fd);
                        close(sstable_fd);
                        close(bmeta_fd);
                        close(csmeta_fd);
                        return std::nullopt;
                    }
                    close(trl_fd);
                }
                if (fsync(bmeta_fd) < 0) {
                    error = std::error_code(errno, std::system_category()); // Sync bmeta failed
                    close(sstable_fd);
                    close(bmeta_fd);
                    close(csmeta_fd);
                    return std::nullopt;
                }
                close(sstable_fd);
                // open a new sstable file
                sstable_id++;
                {
                    std::ostringstream oss;
                    oss << bucket_id << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id;
                    current_sstable_segment_id = oss.str();
                }
                sstable_ids_created.push_back(sstable_id);  // Track new SSTable ID
                std::ostringstream new_sstable_name;
                new_sstable_name << data_directory << "/" << bucket_id << "-" << std::hex << std::setfill('0') << std::setw(4) << sstable_id << ".sst";
                sstable_file_path = new_sstable_name.str();
                sstable_fd = open(sstable_file_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_DIRECT, 0644);
                if (sstable_fd < 0) {
                    error = std::error_code(errno, std::system_category()); // Failed to open new SSTable file
                    close(bmeta_fd);
                    return std::nullopt;
                }
                // Reset state for new SSTable
                total_pages_written = 0;
                last_prefix.clear();
                // NOTE: last_key is NOT cleared — the sorted key stream is continuous
                // across sstable rollovers (see compaction.cpp rollover note).
            }
        }

        // Advance all iterators that had the winning key (skip duplicates)
        for (size_t i = 0; i < iterators.size(); ++i) {
            if (iterators[i] == end_iterators[i]) {
                continue;
            }
            if (iterators[i]->key == min_key) {
                ++iterators[i];
            }
        }
    }

    // Close the final chunk unconditionally: a chunk exists from its first valid
    // page, and zero accumulated separators is a legitimate single-page chunk.
    // (The old guarded emit dropped a zero-separator final chunk entirely —
    // same defect family as compaction's fold; fence off-by-one read misses.)
    size_t actual_pages = (last_byte_pos + 4095) / 4096;
    if (chunk_valid_pages > 0) {
        if (!close_current_chunk(sstable_id * 16384 + total_pages_written + actual_pages)) {
            error = std::make_error_code(std::errc::invalid_argument);
            close(sstable_fd);
            close(bmeta_fd);
            return std::nullopt;
        }
    }
    if (actual_pages > 0) {
        size_t bytes_to_write = actual_pages * 4096;  // block-aligned: O_DIRECT-safe
        page_writer.Submit(sstable_fd, output_buffer, bytes_to_write);
        output_buffer = nullptr;  // owned by the writer from here
        if (int de = page_writer.Drain(); de != 0) {
            error = std::error_code(de, std::system_category());
            close(sstable_fd);
            close(bmeta_fd);
            close(csmeta_fd);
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
        size_t compressed_length_varint_size = VarintSize(chunk.compressed_size);
        
        size_t total_chunk_entry_size = 2*sizeof(uint64_t) + 
                                         sizeof(uint32_t) +
                                         compressed_length_varint_size + chunk.compressed_size;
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
        EncodeVarint(chunk_entry.data() + offset, compressed_length_varint_size, chunk.compressed_size);
        offset += compressed_length_varint_size;
        // Write compressed_chunk_data
        std::memcpy(chunk_entry.data() + offset, chunk.compressed_data.data(), chunk.compressed_size);
        
        // Write to bmeta file
        ssize_t bytes_written_out = write(bmeta_fd, chunk_entry.data(), chunk_entry.size());
        if (bytes_written_out < 0) {
            error = std::error_code(errno, std::system_category()); // Write to bmeta failed
            close(sstable_fd);
            close(bmeta_fd);
            return std::nullopt;
        }
        if (static_cast<size_t>(bytes_written_out) != chunk_entry.size()) {
            error = std::make_error_code(std::errc::io_error); // Incomplete write to bmeta
            close(sstable_fd);
            close(bmeta_fd);
            return std::nullopt;
        }
        
        chunks_written++;
    }

    // Unconditional drain before the final sync: the Drain above sits inside
    // "if (actual_pages > 0)", so when the last buffer happens to be empty
    // mid-loop submits could still be in flight here. Nothing may be
    // outstanding when this run is declared durable.
    if (int de = page_writer.Drain(); de != 0) {
        error = std::error_code(de, std::system_category());
        close(sstable_fd);
        close(bmeta_fd);
        close(csmeta_fd);
        return std::nullopt;
    }

    if (fsync(sstable_fd) < 0) {
        error = std::error_code(errno, std::system_category()); // Final sync failed
        close(sstable_fd);
        close(bmeta_fd);
        close(csmeta_fd);
        return std::nullopt;
    }
    if (trl_map != nullptr) {
        if (!trl_batch.empty()) {
            trl_map->PutHashBatch(trl_batch.data(), trl_batch.size(),
                                  bucket_id_uint16, current_sstable_segment_id);
            trl_batch.clear();
        }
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
            error = std::error_code(errno, std::system_category());
            close(sstable_fd);
            close(bmeta_fd);
            close(csmeta_fd);
            return std::nullopt;
        }
        if (!to_write.empty()) {
            ssize_t n = write(trl_fd, to_write.data(), to_write.size());
            if (n < 0 || static_cast<size_t>(n) != to_write.size()) {
                error = (n < 0) ? std::error_code(errno, std::system_category()) : std::make_error_code(std::errc::io_error);
                close(trl_fd);
                close(sstable_fd);
                close(bmeta_fd);
                close(csmeta_fd);
                return std::nullopt;
            }
        }
        if (fsync(trl_fd) < 0) {
            error = std::error_code(errno, std::system_category());
            close(trl_fd);
            close(sstable_fd);
            close(bmeta_fd);
            close(csmeta_fd);
            return std::nullopt;
        }
        close(trl_fd);
    }
    if (fsync(bmeta_fd) < 0) {
        error = std::error_code(errno, std::system_category()); // Final sync bmeta failed
        close(sstable_fd);
        close(bmeta_fd);
        close(csmeta_fd);
        return std::nullopt;
    }
    close(sstable_fd);
    close(bmeta_fd);

    // Write out metadata files - vpmeta and plmeta
    int vpmeta_fd = open(vpmeta_file_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (vpmeta_fd < 0) {
        error = std::error_code(errno, std::system_category()); // Failed to open vpmeta file
        return std::nullopt;
    }

    // Write valid pages bitmap
    if (!output_valid_pages.empty()) {
        ssize_t bytes_written_out = write(vpmeta_fd, output_valid_pages.data(), output_valid_pages.size());
        if (bytes_written_out < 0) {
            error = std::error_code(errno, std::system_category()); // Write to vpmeta failed
            close(vpmeta_fd);
            return std::nullopt;
        }
        if (static_cast<size_t>(bytes_written_out) != output_valid_pages.size()) {
            error = std::make_error_code(std::errc::io_error); // Incomplete write to vpmeta
            close(vpmeta_fd);
            return std::nullopt;
        }
    }

    // Sync both files
    if (fsync(vpmeta_fd) < 0) {
        error = std::error_code(errno, std::system_category()); // Sync vpmeta failed
        close(vpmeta_fd);
        return std::nullopt;
    }

    close(vpmeta_fd);
    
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
            std::memcpy(csmeta_buffer.data() + offset, sep.data(), sep.size());
            offset += sep.size();
        }
        
        // Write to csmeta file
        ssize_t bytes_written_out = write(csmeta_fd, csmeta_buffer.data(), csmeta_buffer.size());
        if (bytes_written_out < 0) {
            error = std::error_code(errno, std::system_category()); // Write to csmeta failed
            close(csmeta_fd);
            return std::nullopt;
        }
        if (static_cast<size_t>(bytes_written_out) != csmeta_buffer.size()) {
            error = std::make_error_code(std::errc::io_error); // Incomplete write to csmeta
            close(csmeta_fd);
            return std::nullopt;
        }
    }
    
    // Sync csmeta file
    if (fsync(csmeta_fd) < 0) {
        error = std::error_code(errno, std::system_category()); // Sync csmeta failed
        close(csmeta_fd);
        return std::nullopt;
    }
    
    close(csmeta_fd);
    
    // Construct BucketMetadata object from accumulated data
    BucketMetadata metadata;
    metadata.bucket_id = bucket_id;
    
    // Set bucket number (already extracted earlier)
    metadata.bucket_number = bucket_id_uint16;
    
    metadata.valid_pages_bitmap = std::move(output_valid_pages);
    metadata.sstable_ids = std::move(sstable_ids_created);
    
    // Move chunk entries and inter-chunk separators to metadata
    metadata.chunks = std::move(chunk_objects);
    metadata.chunk_separators = std::move(chunk_seps);
    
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