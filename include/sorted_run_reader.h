#ifndef SORTED_RUN_READER_H
#define SORTED_RUN_READER_H

#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace axiom {

// Reads a sorted run: one or more SSTables plus a valid-pages bitmap (.vpmeta).
// All pages reserve a 2-byte header; the reader skips 2 bytes on every page (vpmeta is not used for layout).
class SortedRunReader {
public:
    SortedRunReader() = default;
    ~SortedRunReader();

    SortedRunReader(const SortedRunReader&) = delete;
    SortedRunReader& operator=(const SortedRunReader&) = delete;

    // Open a run: sst_paths in order, and vpmeta_path for the valid-pages bitmap. Returns true on success.
    // skip_leading_partial: the first sstable may begin with the TAIL of a record
    // that started in the preceding (not opened) sstable; use the first page's
    // 2-byte header (offset of the first record START in the page) to begin the
    // stream at the first fresh record instead of at byte 2. Used by partitioned
    // merges opening a contiguous mid-run sstable subset.
    // start_page: begin the stream at this page of the OPENED SUBSET (0 = first
    // page of sst_paths[0]), skipping the pages before it entirely instead of
    // reading and discarding them. A partitioned merge previously scanned its
    // inputs from the subset's first page up to the partition's lower bound,
    // reading up to one sstable (64 MiB) per input per partition off the device
    // purely to throw away -- measured at 4-11% of merge time, all of it O_DIRECT
    // so none of it is absorbed by page cache. The caller derives the page from
    // BucketMetadata::find_candidate_page, which returns the RIGHTMOST page whose
    // fence key is <= the bound, so it can only land at or before the first
    // needed record; MergePartition's existing advance-past-lower-bound loop
    // remains as the correctness backstop.
    // prefetch_depth: chunks kept in flight ahead of the consumer (see PfSlot).
    // 1 reproduces the historical double buffer. The CALLER owns this number
    // because only it knows how many cursors share the device -- depth is a
    // per-merge budget divided across inputs, not a per-reader preference.
    bool Open(const std::vector<std::string>& sst_paths, const std::string& vpmeta_path,
              bool skip_leading_partial = false, uint64_t start_page = 0,
              size_t prefetch_depth = 1);

    void Close();

    // Stream the next key-value pair. key and value are overwritten.
    // Returns true if a pair was read; false when the run is exhausted or on error.
    bool Next(std::vector<uint8_t>& key, std::vector<uint8_t>& value);

    // After Next() returned true, report whether that key or value spanned page boundaries (refill).
    bool LastKeySpannedPages() const { return last_key_spanned_pages_; }
    bool LastValueSpannedPages() const { return last_value_spanned_pages_; }

    // Index into sst_paths_ for the SST containing the next byte to be read (run_stream_offset_ + parse_pos_).
    // Call after consuming data (e.g. after Next()) to track progress; when this value increases, the reader
    // has crossed into the next SST and the previous SST can be unlinked.
    size_t GetCurrentSstIndex() const;

    bool IsOpen() const { return !sst_paths_.empty() && read_buffer_ != nullptr && !vpmeta_.empty(); }

    // When true, Next() logs each entry's key/value varint positions and decoded lengths to stderr.
    void SetEntryLogging(bool enable) { log_entries_ = enable; }

    // Total seconds spent inside RefillBuffer (chunk reads + prefetch
    // collect waits + page-header strip): the reader-side stall budget of a
    // merge body. Per-chunk accounting, not per-record -- negligible overhead.
    double RefillSeconds() const { return refill_seconds_; }

private:
    static constexpr size_t kPageSize = 4096;
    // 1MB read chunks: merge reads are sequential, and the old 16KB requests
    // made every reader chain latency-bound (~0.08ms per 16KB = a ~200MB/s
    // ceiling per stream BEFORE interleaved merge CPU; measured merge bodies
    // moved ~120MB/s total against a 420MB/s device). Large requests amortize
    // the latency; memory cost is (prefetch_depth + 1) MB per open cursor, and
    // the caller keeps the product bounded by dividing a per-merge chunk budget
    // across its inputs (see kPartitionReadChunks).
    static constexpr size_t kReadChunkPages = 256;
    static constexpr size_t kReadChunkBytes = kPageSize * kReadChunkPages;

    bool RefillBuffer();
    bool PageValid(uint64_t global_page) const;
    // Byte offset in the SST file for logical position (0 = first payload byte; valid-page headers count in file).
    size_t LogicalToFileOffset(size_t logical_offset) const;

    std::vector<std::string> sst_paths_;
    std::vector<uint64_t> sst_page_offsets_;  // cumulative pages before each file
    uint64_t total_pages_ = 0;
    std::vector<uint8_t> vpmeta_;

    // PREFETCH RING. A depth-1 double buffer left the merge thread blocked inside
    // pread for 81% of a deep-merge body (measured: refill=11.28s of a 13.88s
    // loop, reproduced within 6% across three runs), because the only overlap it
    // can offer is the PARSE of one chunk against the READ of the next -- and
    // parse is ~1ms against ~11ms. Two things that look like fixes are not:
    // bigger chunks leave that ratio unchanged (both terms scale with size), and
    // splitting one chunk into concurrent pieces leaves the consumer waiting for
    // the whole chunk anyway (measured: 6.6s vs 6.8s, see the note in the .cpp).
    // Only DEPTH fixes it. With D chunks continuously in flight the per-chunk wait
    // amortizes toward read_time/D, and the stream's share of a device it contends
    // for with 8 synchronous point-lookup readers rises in proportion, because
    // throughput at fixed request size is outstanding-requests bound (Little's
    // law), not bandwidth bound. This is what RocksDB's compaction_readahead_size
    // (2MB default, forced nonzero under direct IO) buys with its
    // FilePrefetchBuffer; the ring is the same idea stated explicitly.
    //
    // ONE THREAD PER SLOT: a blocking pread holds exactly one request open, so
    // depth costs threads (there is no io_uring in this build). Slots are issued
    // in stream order and consumed from the head. Two rules are load-bearing:
    //   - A head that does not match the exact (fd, offset, bytes) RefillBuffer
    //     needs drains the ring and falls back to a direct read. Degraded, never
    //     wrong. Only chunks lying wholly inside the current sstable are issued,
    //     so in practice this fires once per rollover.
    //   - The ring is DRAINED BEFORE EVERY close(current_fd_). A worker blocked in
    //     pread on a closed descriptor is not merely an EBADF: the number can be
    //     reused by another thread's open() and the read would then land in our
    //     buffer from the wrong file.
    static constexpr size_t kMaxPrefetchDepth = 8;
    struct PfSlot {
        uint8_t* buf = nullptr;   // owned by the worker while pending
        int fd = -1;
        off_t off = 0;
        size_t bytes = 0;
        ssize_t n = 0;
        bool pending = false;     // issued, worker has not finished
        bool done = false;        // result ready to collect
        std::thread worker;       // started lazily on this slot's first issue
    };
    std::array<PfSlot, kMaxPrefetchDepth> pf_slots_;
    size_t pf_depth_ = 1;         // slots in use
    size_t pf_head_ = 0;          // next slot to consume
    size_t pf_count_ = 0;         // slots issued and not yet consumed
    uint64_t pf_next_page_ = 0;   // global page of the next chunk to issue
    std::mutex pf_mu_;
    std::condition_variable pf_cv_;
    bool pf_shutdown_ = false;

    // Top the ring up to pf_depth_ with the chunks that follow the stream
    // position, issuing only whole chunks inside [file_start_page, file_end_page).
    void PrefetchWorkerLoop(size_t slot);   // one slot's pread loop, until shutdown
    void FillPrefetchRing(int fd, uint64_t file_start_page, uint64_t file_end_page);
    // Take the head slot if it is exactly the request described; swaps its buffer
    // into read_buffer_ and returns its byte count. Returns -1 on any mismatch
    // (having drained the ring) so the caller reads directly.
    ssize_t ConsumePrefetchHead(int fd, off_t off, size_t bytes);
    void DrainPrefetchRing();     // await every pending slot, empty the ring
    void StopPrefetchWorkers();   // drain, join, free slot buffers

    size_t current_sst_index_ = 0;
    int current_fd_ = -1;
    uint64_t global_page_ = 0;

    uint8_t* read_buffer_ = nullptr;       // O_DIRECT-aligned, for reading pages
    std::vector<uint8_t> logical_buffer_;  // KV stream (valid page headers stripped)
    size_t parse_pos_ = 0;
    size_t run_stream_offset_ = 0;         // bytes consumed from run so far (for logging positions)

    double refill_seconds_ = 0.0;           // cumulative RefillBuffer wall time
    bool last_key_spanned_pages_ = false;   // last returned KV had key that crossed pages
    bool last_value_spanned_pages_ = false; // last returned KV had value that crossed pages
    bool log_entries_ = false;             // when true, log each entry's varint/position info to stderr
    bool pending_initial_skip_ = false;    // drop leading straddler-tail bytes until the first
                                           // page-header-marked fresh record (see Open)
};

}  // namespace axiom

#endif  // SORTED_RUN_READER_H
