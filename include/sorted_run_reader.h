#ifndef SORTED_RUN_READER_H
#define SORTED_RUN_READER_H

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <system_error>
#include "record_format.h"
#include "diagnostic.h"
#include "bucket_metadata.h"
#include <optional>

namespace axiom {

class CompactionReadPipeline;
class OptionalCompactionIo;
class IoRetryContext;

// Reads a sorted run from one or more SSTables. All pages reserve a 2-byte
// header; the stream skips those bytes directly. The metadata stem identifies
// the persisted codec and committed minimum SST extents when the caller does
// not supply an immutable extent snapshot. No bitmap is needed for decoding.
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
    // start_page: begin the stream at this fixed-slot page of the OPENED SUBSET
    // (0 = first page of sst_paths[0]). Each SST occupies a 16384-page metadata
    // slot even when its physical file is short; Open translates that address
    // to the reader's densely concatenated physical-page space. A partitioned
    // merge previously scanned its
    // inputs from the subset's first page up to the partition's lower bound,
    // reading up to one sstable (64 MiB) per input per partition off the device
    // purely to throw away -- measured at 4-11% of merge time, all of it O_DIRECT
    // so none of it is absorbed by page cache. The caller derives the page from
    // BucketMetadata::find_candidate_page, which returns the RIGHTMOST page whose
    // fence key is <= the bound, so it can only land at or before the first
    // needed record; MergePartition's existing advance-past-lower-bound loop
    // remains as the correctness backstop.
    // read_chunk_bytes: zero retains the process default; an explicit size
    // must be a nonzero multiple of 4096. Invalid sizes fail Open rather than
    // rounding up beyond a caller's aggregate reader-memory reservation.
    bool Open(const std::vector<std::string>& sst_paths, const std::string& vpmeta_path,
              bool skip_leading_partial = false, uint64_t start_page = 0,
              bool enable_prefetch = true,
              CompactionReadPipeline* read_pipeline = nullptr,
              size_t read_chunk_bytes = 0,
              OptionalCompactionIo* optional_io = nullptr,
              // Zero discovers the codec from the run metadata, retaining
              // legacy decoding for raw SST fixtures without metadata.
              uint32_t record_format = 0,
              uint64_t record_base_seq = 0, uint64_t legacy_sequence = 0,
              uint32_t page_format = 0, uint32_t checksum_kind = 0,
              DiagnosticContext diagnostics = current_diagnostic_context,
              // One compact snapshot per source run, shared by its callers.
              // Borrowed only during Open; no fence metadata stays resident in
              // the reader. source_sst_begin identifies sst_paths[0] within
              // this immutable ordinal map, including sparse physical IDs.
              // Without a snapshot, existing persisted metadata is discovered
              // even when the caller supplies an explicit codec.
              const SstableReadExtents* committed_extents = nullptr,
              size_t source_sst_begin = 0,
              // Explicit asynchronous failure owner, borrowed through Close.
              // Default null preserves standalone scopes: PrimePrefetch never
              // retains an ambient retry context on the caller's behalf.
              IoRetryContext* completion_owner = nullptr);

    // Issue the first chunk without consuming it. Cooperative MergePartition
    // calls this on every opened cursor before asking any cursor for its first
    // record, filling the database-wide bounded async service across ranges.
    void PrimePrefetch();

    void Close();

    // Stream the next key-value pair. key and value are overwritten.
    // Returns true if a pair was read; false when the run is exhausted or on error.
    bool Next(std::vector<uint8_t>& key, std::vector<uint8_t>& value);
    uint64_t LastSequence() const { return last_sequence_; }
    RecordType LastType() const { return last_type_; }
    std::error_code Status() const { return status_; }

    struct RecordView {
        const uint8_t* key_data = nullptr;
        size_t key_size = 0;
        const uint8_t* value_data = nullptr;
        size_t value_size = 0;
        // Non-null only for a record borrowed from the current read buffer.
        // Contains canonical key/value varints and the original payload, with page
        // headers already stripped. No second encoded-record buffer exists.
        const uint8_t* encoded_data = nullptr;
        size_t encoded_size = 0;
        uint64_t sequence = 0;
        RecordType type = RecordType::kPut;

        bool IsBorrowed() const { return encoded_data != nullptr; }
    };

    // Stream a record without copying when its complete encoding is in the
    // current read buffer. A cross-refill/noncanonical record (or logging mode) uses
    // the SAME key/value vectors supplied by a traditional Next() caller as
    // its fallback storage; the reader adds no record-sized allocation.
    //
    // All returned pointers remain valid until this reader's next Next(),
    // NextView(), Open(), Close(), or destruction. Other readers and this
    // reader's asynchronous spare-buffer prefetch do not invalidate them.
    // Keep fallback_key/fallback_value alive and unmodified while using the
    // view. On the borrowed path those vectors are left completely unchanged;
    // on fallback they have Next()'s overwrite semantics. On failure view is
    // reset to empty. As with Next(), advances on one reader are single-owner.
    bool NextView(RecordView& view, std::vector<uint8_t>& fallback_key,
                  std::vector<uint8_t>& fallback_value);

    // After Next()/NextView() returned true, report whether that key or value
    // required a reader refill. Physical pages inside one chunk are contiguous.
    bool LastKeySpannedPages() const { return last_key_spanned_pages_; }
    bool LastValueSpannedPages() const { return last_value_spanned_pages_; }

    // Index into sst_paths_ for the SST containing the next byte to be read (run_stream_offset_ + parse_pos_).
    // Call after consuming data (e.g. after Next()) to track progress; when this value increases, the reader
    // has crossed into the next SST and the previous SST can be unlinked.
    size_t GetCurrentSstIndex() const;

    // SST containing the record returned by the most recent successful Next.
    // Unlike GetCurrentSstIndex this never points beyond a prefetched but not
    // yet emitted cursor key, so it is a safe source-retirement frontier.
    size_t GetLastRecordSstIndex() const { return last_record_sst_index_; }
    size_t GetLastRecordPage() const { return last_record_page_; }
    // The same page in the fence metadata's fixed 16384-page SST slots. It
    // differs from the dense page above once a short SST precedes the record,
    // as in runs stitched from independently written lanes.
    size_t GetLastRecordSlotPage() const {
        const size_t sst = last_record_sst_index_;
        return sst * kPagesPerSstable + static_cast<size_t>(last_record_page_ - sst_page_offsets_[sst]);
    }

    bool IsOpen() const { return !sst_paths_.empty() && read_buffer_ != nullptr; }

    // When true, Next() logs each entry's key/value varint positions and decoded lengths to stderr.
    void SetEntryLogging(bool enable) { log_entries_ = enable; }

    // Total seconds spent inside RefillBuffer (chunk reads + prefetch
    // collect waits + page-header strip): the reader-side stall budget of a
    // merge body. Per-chunk accounting, not per-record -- negligible overhead.
    double RefillSeconds() const { return refill_seconds_; }

    // Conservative resident admission for one open cursor.  Prefetch normally
    // owns both the current and spare chunks; mmap failure may make the real
    // footprint smaller, never larger. Cooperative readers populate these
    // same chunks once and reuse their pages until Close(), rather than
    // discarding consumed pages and refaulting them on the shared I/O thread.
    // This is an admission ceiling, not a claim of identical sampled RSS to
    // progressive-discard readers. Pass the same optional chunk size as
    // Open. Zero is returned for an invalid explicit size, which Open rejects.
    static size_t ResidentBufferBytes(bool enable_prefetch,
                                      size_t read_chunk_bytes = 0) {
        const size_t chunk = read_chunk_bytes == 0
            ? ReadChunkBytes() : read_chunk_bytes;
        if (chunk == 0 || chunk % kPageSize != 0) return 0;
        if (!enable_prefetch) return chunk;
        return chunk > static_cast<size_t>(-1) / 2
            ? static_cast<size_t>(-1) : chunk * 2;
    }

private:
    std::optional<DiagnosticOwner> diagnostics_;
    template<class Formatter>
    void LogDiagnostic(LogLevel level, std::string_view component, Formatter&& format) const noexcept {
        if (diagnostics_) diagnostics_->Log(level, component, std::forward<Formatter>(format));
        else LogCurrentDiagnostic(level, component, std::forward<Formatter>(format));
    }
    static constexpr size_t kPageSize = 4096;
    static constexpr size_t kPagesPerSstable = 16384;
    // 1MB read chunks: merge reads are sequential, and the old 16KB requests
    // made every reader chain latency-bound (~0.08ms per 16KB = a ~200MB/s
    // ceiling per stream BEFORE interleaved merge CPU; measured merge bodies
    // moved ~120MB/s total against a 420MB/s device). Large requests amortize
    // the latency; memory cost is 1MB per open cursor (bounded: ~16 cursors
    // per merge worst case).
    // SIZE WAS NEVER SWEPT. The prior work quartered this chunk (4x256KB
    // concurrent preads, no effect on refill) and from that concluded read DEPTH
    // was a dead end -- correct, but it left read SIZE unexplored, and size is the
    // only knob that changes bandwidth efficiency per request on a channel that is
    // actually saturated. Measured 2026-07-30: in a deep-merge window cmp-rd 335 +
    // get-rd 37 = 372 MiB/s against a ~360-386 read ceiling, with per-Get pread at
    // 438us versus 39.6us in a window with no compaction reads (11x). Reads compete
    // with READS there; the write channel is ~94% independent and has headroom.
    // Runtime-tunable so one binary sweeps it. Memory is bounded by CURSORS, never
    // by item count: 2 buffers x chunk x (K inputs x partitions), so ~32MB per merge
    // at 1MB and ~128MB at 4MB -- check RSS before adopting anything above 2MB.
    static size_t ReadChunkPages() {
        static const size_t v = [] {
            const char* e = std::getenv("AXIOM_CMP_READ_PAGES");
            const long n = e ? std::strtol(e, nullptr, 10) : 256;
            return static_cast<size_t>(n > 0 ? n : 256);
        }();
        return v;
    }
    static size_t ReadChunkBytes() { return kPageSize * ReadChunkPages(); }

    bool RefillBuffer();
    bool EnsurePayload(bool* refilled = nullptr);
    bool ReadStreamByte(uint8_t* byte, bool* refilled = nullptr);
    bool ReadStreamVarint(uint32_t* value, uint8_t bytes[5],
                          size_t* byte_count, bool* refilled = nullptr);
    bool ReadStreamVarint64(uint64_t* value, bool* refilled = nullptr);
    bool CopyStreamBytes(std::vector<uint8_t>* out, size_t count,
                         bool* refilled = nullptr);
    void ReleaseRecordView() noexcept;
    void DiscardConsumedPrefix() noexcept;
    void DiscardConsumedBuffer() noexcept;
    size_t SstIndexForLogicalOffset(size_t logical_offset) const;
    // Byte offset in the SST file for logical position (0 = first payload byte; valid-page headers count in file).
    size_t LogicalToFileOffset(size_t logical_offset) const;

    std::vector<std::string> sst_paths_;
    uint32_t record_format_ = kLegacyRecordFormat;
    uint32_t page_format_ = 1;
    size_t page_end_ = kPageSize;
    uint64_t record_base_seq_ = 0;
    uint64_t legacy_sequence_ = 0;
    uint64_t last_sequence_ = 0;
    RecordType last_type_ = RecordType::kPut;
    std::error_code status_;
    std::vector<uint64_t> sst_page_offsets_;  // cumulative pages before each file
    uint64_t total_pages_ = 0;

    // PREFETCH. RefillBuffer's 1MB O_DIRECT read left the merge thread idle for
    // its whole duration: a ~500MB input run is ~500 such reads at ~3ms, ~1.5s
    // blocked against a measured ~5.6s merge body (~27%). Bigger chunks cannot
    // help -- the transfer is bandwidth-bound -- and fadvise/readahead are inert
    // under O_DIRECT, so the only recovery is overlapping the read with the parse.
    //
    // Cooperative compaction submits the NEXT chunks of all cursors to one
    // database-owned io_uring service; legacy callers retain the
    // persistent-worker fallback.
    // Either mechanism fills spare_buffer_ while the consumer parses read_buffer_.
    // Positional reads mean the shared fd has no file offset to race on. The
    // prefetch is consumed only on an EXACT (fd, offset, bytes) match with what
    // RefillBuffer needs, so any mis-prediction -- notably sstable rollover --
    // discards it and falls back to a direct read: degraded, never wrong.
    uint8_t* spare_buffer_ = nullptr;
    bool prefetch_enabled_ = true;
    std::thread pf_worker_;       // legacy fallback only; never used with a ring
    std::mutex pf_mu_;
    std::condition_variable pf_cv_;
    bool pf_shutdown_ = false;
    bool pf_inflight_ = false;   // worker has a request it has not finished
    bool pf_done_ = false;       // result ready to collect
    bool pf_valid_ = false;      // a prefetch was issued and not yet consumed
    CompactionReadPipeline* read_pipeline_ = nullptr;  // range-task lifetime
    IoRetryContext* completion_owner_ = nullptr; // explicit; outlives Close
    OptionalCompactionIo* optional_io_ = nullptr; // owner drains every range
    uint64_t pf_token_ = 0;
    ssize_t pf_n_ = 0;
    int pf_fd_ = -1;
    off_t pf_off_ = 0;
    size_t pf_bytes_ = 0;
    size_t pf_max_transfer_bytes_ = 0;
    void StartPrefetchWorker();
    void StopPrefetchWorker();
    void IssuePrefetch(int fd, off_t off, size_t bytes);
    ssize_t CollectPrefetch();

    size_t current_sst_index_ = 0;
    int current_fd_ = -1;
    size_t current_max_transfer_bytes_ = 0;
    uint64_t global_page_ = 0;
    size_t last_record_sst_index_ = 0;
    size_t last_record_page_ = 0;

    uint8_t* read_buffer_ = nullptr;       // O_DIRECT-aligned; payload compacted in place
    size_t read_chunk_bytes_ = 0;         // exact allocation/read size for this cursor
    // KV stream inside read_buffer_ after its per-page two-byte headers have
    // been compacted away. Keeping a second chunk-sized logical vector here
    // duplicated every live reader's payload solely to make it contiguous.
    size_t payload_bytes_ = 0;
    size_t parse_pos_ = 0;
    size_t discarded_prefix_bytes_ = 0;
    size_t run_stream_offset_ = 0;         // logical offset represented by read_buffer_[0]
    // NextView may expose consumed bytes. Do not discard that prefix until
    // the next advance has ended the caller's borrow; no extra buffer is held.
    bool record_view_outstanding_ = false;

    double refill_seconds_ = 0.0;           // cumulative RefillBuffer wall time
    bool last_key_spanned_pages_ = false;   // last returned KV had key that crossed pages
    bool last_value_spanned_pages_ = false; // last returned KV had value that crossed pages
    bool log_entries_ = false;             // when true, log each entry's varint/position info to stderr
    bool pending_initial_skip_ = false;    // drop leading straddler-tail bytes until the first
                                           // page-header-marked fresh record (see Open)
};

}  // namespace axiom

#endif  // SORTED_RUN_READER_H
