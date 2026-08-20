#include "sorted_run_reader.h"
#include "compaction_read_pipeline.h"
#include "io_account.h"
#include "io_retry.h"
#include "varint.h"
#include <fcntl.h>
#include <unistd.h>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <sys/stat.h>
#include <algorithm>
#include <chrono>
#include <iostream>
#include <iomanip>

namespace axiom {

namespace {

constexpr int kODirectFlags = O_RDONLY | O_DIRECT;

static void LogVarintHex(const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; i++)
        std::cerr << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(p[i]);
    std::cerr << std::dec;
}

}  // namespace

SortedRunReader::~SortedRunReader() {
    Close();
}

bool SortedRunReader::Open(const std::vector<std::string>& sst_paths, const std::string& vpmeta_path,
                           bool skip_leading_partial, uint64_t start_page,
                           bool enable_prefetch,
                           CompactionReadPipeline* read_pipeline) {
    Close();
    if (sst_paths.empty()) {
        std::cerr << "[SortedRunReader::Open] sst_paths empty" << std::endl;
        return false;
    }
    prefetch_enabled_ = enable_prefetch;
    read_pipeline_ = read_pipeline;
    pending_initial_skip_ = skip_leading_partial;

    sst_paths_ = sst_paths;
    sst_page_offsets_.clear();
    sst_page_offsets_.push_back(0);
    total_pages_ = 0;

    for (size_t i = 0; i < sst_paths.size(); i++) {
        const std::string& path = sst_paths[i];
        struct stat st;
        if (stat(path.c_str(), &st) != 0) {
            std::cerr << "[SortedRunReader::Open] stat failed path=" << path << " errno=" << errno << " " << strerror(errno) << std::endl;
            return false;
        }
        if ((st.st_size % kPageSize) != 0) {
            std::cerr << "[SortedRunReader::Open] sst size not multiple of page path=" << path << " size=" << st.st_size << " kPageSize=" << kPageSize << std::endl;
            return false;
        }
        uint64_t pages = static_cast<uint64_t>(st.st_size) / kPageSize;
        total_pages_ += pages;
        sst_page_offsets_.push_back(total_pages_);
    }

    size_t vpmeta_size = (total_pages_ + 7) / 8;
    vpmeta_.resize(vpmeta_size);
    int vpfd = open(vpmeta_path.c_str(), O_RDONLY);
    if (vpfd < 0) {
        // Incrementally sealed output fragments may have only the canonical
        // rmeta image. The stream reader never consults vpmeta for layout, so
        // retain a correctly-sized dummy bitmap instead of rejecting an
        // otherwise complete run.
        vpmeta_.assign(vpmeta_size, 0);
    } else {
        ssize_t nvp = read(vpfd, vpmeta_.data(), vpmeta_size);
        close(vpfd);
        if (nvp < 0 || static_cast<size_t>(nvp) != vpmeta_size) {
            std::cerr << "[SortedRunReader::Open] vpmeta read size wrong path=" << vpmeta_path << " expected=" << vpmeta_size << " got=" << nvp << " errno=" << errno << std::endl;
            vpmeta_.clear();
            return false;
        }
    }

    void* aligned = ::mmap(nullptr, ReadChunkBytes(), PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (aligned == MAP_FAILED) {
        std::cerr << "[SortedRunReader::Open] read-buffer mmap failed" << std::endl;
        vpmeta_.clear();
        return false;
    }
    read_buffer_ = static_cast<uint8_t*>(aligned);
    if (prefetch_enabled_) {
        void* aligned2 = ::mmap(nullptr, ReadChunkBytes(), PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (aligned2 != MAP_FAILED) {
            spare_buffer_ = static_cast<uint8_t*>(aligned2);   // prefetch target
        }
    }

    // Fence metadata addresses every SST in a fixed 16384-page slot, including
    // short files at partition boundaries. The stream reader concatenates only
    // physical pages, so translate (slot, page-in-slot) through the file-size
    // offsets before positioning. Treating the fixed-slot address as a dense
    // page silently skipped data whenever a short mid-run SST preceded the
    // candidate and enough later files kept the wrong dense offset in range.
    //
    // An invalid hint is IGNORED, not clamped. Falling back to zero costs the
    // old prefix scan and cannot omit a record owned by this partition.
    const uint64_t fixed_start_sst = start_page / kPagesPerSstable;
    const uint64_t start_page_in_sst = start_page % kPagesPerSstable;
    if (fixed_start_sst >= sst_paths_.size() ||
        start_page_in_sst >=
            sst_page_offsets_[static_cast<size_t>(fixed_start_sst) + 1] -
                sst_page_offsets_[static_cast<size_t>(fixed_start_sst)]) {
        start_page = 0;
    } else {
        start_page = sst_page_offsets_[static_cast<size_t>(fixed_start_sst)] +
                     start_page_in_sst;
    }
    size_t dense_start_sst = 0;
    for (size_t s = 0; s + 1 < sst_page_offsets_.size(); ++s) {
        if (sst_page_offsets_[s] <= start_page) dense_start_sst = s;
        else break;
    }
    current_sst_index_ = dense_start_sst;
    global_page_ = start_page;
    logical_buffer_.clear();
    parse_pos_ = 0;
    // run_stream_offset_ is the logical byte offset of the buffer start, the same
    // page * payload_per_page relation the sstable-rollover path uses.
    run_stream_offset_ = static_cast<size_t>(start_page) * (kPageSize - 2);
    // Landing mid-run, the first page can hold the tail of a record that started
    // on an earlier page; the page's 2-byte header points at the first fresh
    // record, which is exactly what the leading-partial skip consumes.
    if (start_page > 0) pending_initial_skip_ = true;

    current_fd_ = open(sst_paths_[current_sst_index_].c_str(), kODirectFlags);
    if (current_fd_ < 0) {
        std::cerr << "[SortedRunReader::Open] sst open(O_DIRECT) failed path=" << sst_paths_[current_sst_index_] << " errno=" << errno << " " << strerror(errno) << std::endl;
        (void)::munmap(read_buffer_, ReadChunkBytes());
        read_buffer_ = nullptr;
        if (spare_buffer_) {
            (void)::munmap(spare_buffer_, ReadChunkBytes());
            spare_buffer_ = nullptr;
        }
        vpmeta_.clear();
        return false;
    }

    return true;
}

void SortedRunReader::Close() {
    // ORDER IS LOAD-BEARING: the prefetch worker holds spare_buffer_ and the fd,
    // so it must be stopped before either is released or it preads into freed
    // memory / a closed descriptor.
    if (read_pipeline_ != nullptr && pf_valid_) (void)CollectPrefetch();
    StopPrefetchWorker();
    if (current_fd_ >= 0) {
        close(current_fd_);
        current_fd_ = -1;
    }
    if (read_buffer_) {
        (void)::munmap(read_buffer_, ReadChunkBytes());
        read_buffer_ = nullptr;
    }
    if (spare_buffer_) {
        (void)::munmap(spare_buffer_, ReadChunkBytes());
        spare_buffer_ = nullptr;
    }
    pf_fd_ = -1;
    pf_off_ = 0;
    pf_bytes_ = 0;
    pf_token_ = 0;
    read_pipeline_ = nullptr;
    logical_buffer_.clear();
    parse_pos_ = 0;
    run_stream_offset_ = 0;
    pending_initial_skip_ = false;
    prefetch_enabled_ = true;
    vpmeta_.clear();
    sst_paths_.clear();
    sst_page_offsets_.clear();
    total_pages_ = 0;
    current_sst_index_ = 0;
    global_page_ = 0;
    last_record_sst_index_ = 0;
}

bool SortedRunReader::PageValid(uint64_t global_page) const {
    if (global_page >= total_pages_) return false;
    size_t byte_idx = global_page / 8;
    size_t bit_idx = global_page % 8;
    return (vpmeta_[byte_idx] & (1u << bit_idx)) != 0;
}

size_t SortedRunReader::LogicalToFileOffset(size_t logical_offset) const {
    const size_t payload_per_page = kPageSize - 2;  // all pages reserve 2-byte header
    size_t remaining = logical_offset;
    for (uint64_t p = 0; p < total_pages_; p++) {
        if (remaining < payload_per_page) {
            return p * kPageSize + 2 + remaining;
        }
        remaining -= payload_per_page;
    }
    return total_pages_ * kPageSize;
}

size_t SortedRunReader::GetCurrentSstIndex() const {
    if (sst_paths_.empty() || sst_page_offsets_.size() <= 1) return 0;
    const size_t payload_per_page = kPageSize - 2;
    const size_t logical_offset = run_stream_offset_ + parse_pos_;
    const uint64_t page_index = static_cast<uint64_t>(logical_offset / payload_per_page);
    for (size_t i = 0; i < sst_paths_.size(); ++i) {
        if (page_index < sst_page_offsets_[i + 1])
            return i;
    }
    return sst_paths_.size() - 1;
}

// NOTE (measured twice, do not re-try): depth WITHIN ONE CURSOR is not the lever.
//   1. Quartering each 1MB chunk into 4 concurrent 256KB preads did not move
//      refill (6.6s vs 6.8s on the deep-merge body).
//   2. A full prefetch RING -- depth 4 per cursor, 8 chunks in flight per
//      partition, one pread thread per slot -- was built, gated and reverted
//      (a3fcac6, reverted here). On the 2-input deep merge it made refill
//      slightly WORSE: 12.41/12.77s versus 11.12/11.97 (ft8), 11.28/11.29
//      (segs), 10.64/11.15 (ft4), with the loop unchanged at 12.79/13.24 vs
//      12.97/13.24. Whole-run cost: churn meanLat 673us vs 256-296us baseline
//      and a 3593us worst window vs 596-936us, for churn meanW 857k inside the
//      773-905k baseline band. Correctness was fine (both 20M sweeps missing 0,
//      streams byte-identical at depths 1/4/8) -- it simply does not pay.
// WHY, from iostat aligned to the merges: inside a deep-merge window the device
// is already at its read ceiling (394-400 MB/s against fio's 409 at qd32, with
// writes at 287-358 for 681-758 MB/s combined against a ~740 mixed ceiling).
// Past the ceiling extra depth buys queue, not bandwidth -- aqu-sz went to
// 100-235 and r_await to 35-57ms, so four chunks at 50ms cost what one chunk at
// 11ms did. Little's law in equilibrium at a saturated resource.
// The new cooperative executor changed the shape: only four range workers remain,
// and disabling their per-cursor lookahead leaves too few aggregate requests.
// One queued lookahead per cursor through a service globally capped at the range
// worker count restores cross-cursor overlap without repeating the rejected
// multi-chunk-per-cursor experiment or its thread/depth multiplication.
// The real shape of the older experiment was BURSTINESS: between merges the
// same device runs at 275-500 MB/s combined (37-68% of ceiling), and bandwidth
// left idle there cannot be banked for the burst. That is a pacing problem.

void SortedRunReader::StartPrefetchWorker() {
    if (pf_worker_.joinable()) return;
    pf_worker_ = std::thread([this]() {
        std::unique_lock<std::mutex> lk(pf_mu_);
        for (;;) {
            pf_cv_.wait(lk, [this]() { return pf_shutdown_ || pf_inflight_; });
            if (pf_shutdown_) return;
            const int fd = pf_fd_;
            const off_t off = pf_off_;
            const size_t bytes = pf_bytes_;
            uint8_t* const dst = spare_buffer_;
            lk.unlock();
            // pread: no shared file offset, so the consumer can read the same fd
            // concurrently without an lseek race.
            ssize_t n = -1;
            if (fd >= 0 && bytes > 0 && dst != nullptr) {
                IoScope io(IoAccount::kCompactRead, bytes);
                n = pread(fd, dst, bytes, off);
                io.Settle(n);
            }
            lk.lock();
            pf_n_ = n;
            pf_inflight_ = false;
            pf_done_ = true;
            pf_cv_.notify_all();
        }
    });
}

void SortedRunReader::StopPrefetchWorker() {
    if (!pf_worker_.joinable()) return;
    {
        std::lock_guard<std::mutex> lk(pf_mu_);
        pf_shutdown_ = true;
        pf_cv_.notify_all();
    }
    pf_worker_.join();
    std::lock_guard<std::mutex> lk(pf_mu_);
    pf_shutdown_ = false;
    pf_inflight_ = false;
    pf_done_ = false;
    pf_valid_ = false;
}

void SortedRunReader::IssuePrefetch(int fd, off_t off, size_t bytes) {
    if (!prefetch_enabled_ || spare_buffer_ == nullptr || fd < 0 || bytes == 0)
        return;
    if (read_pipeline_ == nullptr) StartPrefetchWorker();
    std::lock_guard<std::mutex> lk(pf_mu_);
    if (pf_inflight_ || pf_done_) return;   // one outstanding at a time
    pf_fd_ = fd;
    pf_off_ = off;
    pf_bytes_ = bytes;
    pf_n_ = 0;
    pf_inflight_ = true;
    pf_done_ = false;
    pf_valid_ = true;
    if (read_pipeline_ != nullptr) {
        pf_token_ = read_pipeline_->Submit(fd, spare_buffer_, bytes, off);
        if (pf_token_ == 0) {
            pf_inflight_ = false;
            pf_valid_ = false;
        }
        return;
    }
    pf_cv_.notify_all();
}

ssize_t SortedRunReader::CollectPrefetch() {
    if (read_pipeline_ != nullptr) {
        const uint64_t token = pf_token_;
        if (!pf_valid_ || token == 0) return -1;
        const ssize_t n = read_pipeline_->Wait(token);
        pf_token_ = 0;
        pf_inflight_ = false;
        pf_done_ = false;
        pf_valid_ = false;
        return n;
    }
    std::unique_lock<std::mutex> lk(pf_mu_);
    if (!pf_valid_) return -1;
    pf_cv_.wait(lk, [this]() { return pf_done_ || pf_shutdown_; });
    const ssize_t n = pf_done_ ? pf_n_ : -1;
    pf_done_ = false;
    pf_valid_ = false;
    return n;
}

void SortedRunReader::PrimePrefetch() {
    if (!prefetch_enabled_ || current_fd_ < 0 || global_page_ >= total_pages_)
        return;
    const uint64_t file_start = sst_page_offsets_[current_sst_index_];
    const uint64_t file_end = sst_page_offsets_[current_sst_index_ + 1];
    size_t pages = ReadChunkPages();
    pages = std::min<size_t>(pages, static_cast<size_t>(total_pages_ - global_page_));
    pages = std::min<size_t>(pages, static_cast<size_t>(file_end - global_page_));
    if (pages != 0)
        IssuePrefetch(current_fd_,
                      static_cast<off_t>((global_page_ - file_start) * kPageSize),
                      pages * kPageSize);
}

bool SortedRunReader::RefillBuffer() {
    const auto rf0 = std::chrono::steady_clock::now();
    struct RefillTimer {
        std::chrono::steady_clock::time_point t0;
        double& acc;
        ~RefillTimer() {
            acc += std::chrono::duration<double>(
                std::chrono::steady_clock::now() - t0).count();
        }
    } rt{rf0, refill_seconds_};
    if (global_page_ >= total_pages_) return false;
    if (current_fd_ < 0) return false;

    uint64_t file_start_page = sst_page_offsets_[current_sst_index_];
    uint64_t offset_in_file = (global_page_ - file_start_page) * kPageSize;

    size_t pages_to_read = ReadChunkPages();
    if (global_page_ + pages_to_read > total_pages_) {
        pages_to_read = static_cast<size_t>(total_pages_ - global_page_);
    }
    size_t bytes_to_read = pages_to_read * kPageSize;

    const off_t seek_off = static_cast<off_t>(offset_in_file);

    // Consume the prefetched chunk only on an EXACT match; anything else
    // (notably sstable rollover) discards it and reads directly. A FAILED
    // prefetch is not retried — it degrades to the sync pread below, which
    // is where environmental refusals block and retry (io_retry.h).
    ssize_t n;
    bool used_prefetch = false;
    {
        std::unique_lock<std::mutex> lk(pf_mu_);
        used_prefetch = pf_valid_ && pf_fd_ == current_fd_ && pf_off_ == seek_off &&
                        pf_bytes_ == bytes_to_read;
    }
    if (used_prefetch) {
        n = CollectPrefetch();
        if (n > 0) std::swap(read_buffer_, spare_buffer_);
    } else {
        if (pf_valid_) CollectPrefetch();   // drain a stale one before reusing spare
        n = -1;
    }
    if (!used_prefetch || n <= 0) {
        for (uint64_t attempt = 0;; ) {
            int e_ = 0;
            if (InjectIoFailure("cmp-pread")) {
                e_ = EIO;
            } else {
                IoScope io(IoAccount::kCompactRead, bytes_to_read);
                n = pread(current_fd_, read_buffer_, bytes_to_read, seek_off);
                io.Settle(n);
                if (n >= 0) break;
                e_ = errno ? errno : EIO;
            }
            if (IoErrnoIsBug(e_)) {
                std::cerr << "[SortedRunReader] FATAL bug-class pread errno=" << e_
                          << " page=" << global_page_ << std::endl;
                std::abort();
            }
            IoRetryBackoff("cmp-pread", e_, ++attempt);
        }
    }
    if (n <= 0) {
        if (n == 0 && current_sst_index_ + 1 < sst_paths_.size()) {
            close(current_fd_);
            current_fd_ = -1;
            current_sst_index_++;
            global_page_ = sst_page_offsets_[current_sst_index_];
            // Rollover open of a file we own mid-merge: ENOENT is impossible
            // by lifecycle (inputs are deleted only at commit) — a vanish
            // here is the [compact-enoent] anomaly class and silently ending
            // the cursor would DROP its remaining keys from the merge while
            // the inputs still get deleted at commit. Fail loudly instead;
            // genuine environmental refusals block and retry.
            for (uint64_t attempt = 0;; ) {
                current_fd_ = open(sst_paths_[current_sst_index_].c_str(), kODirectFlags);
                if (current_fd_ >= 0) break;
                const int e_ = errno ? errno : EIO;
                if (e_ == ENOENT || IoErrnoIsBug(e_)) {
                    std::cerr << "[SortedRunReader] FATAL: mid-merge input open "
                              << "errno=" << e_ << " path="
                              << sst_paths_[current_sst_index_] << std::endl;
                    std::abort();
                }
                IoRetryBackoff("sst-rollover-open", e_, ++attempt);
            }
            return RefillBuffer();
        }
        // pread returned 0 below total_pages_ with no next file: the file is
        // shorter than its metadata claims. Returning false here silently
        // ended the cursor and dropped its remaining keys from the merge
        // output — while commit still deleted the inputs. Loud abort.
        std::cerr << "[SortedRunReader] FATAL: unexpected EOF at page " << global_page_
                  << " of " << total_pages_ << " (" << sst_paths_[current_sst_index_]
                  << ")" << std::endl;
        std::abort();
    }

    size_t bytes_read = static_cast<size_t>(n);
    size_t num_pages = bytes_read / kPageSize;

    // Overlap the NEXT chunk's read with parsing this one. Same file only --
    // rollover changes the fd, and a wrong guess would simply be discarded.
    {
        const uint64_t next_page = global_page_ + num_pages;
        const uint64_t file_end_page = sst_page_offsets_[current_sst_index_ + 1];
        if (next_page < total_pages_ && next_page < file_end_page) {
            size_t pf_pages = ReadChunkPages();
            if (next_page + pf_pages > total_pages_)
                pf_pages = static_cast<size_t>(total_pages_ - next_page);
            if (next_page + pf_pages > file_end_page)
                pf_pages = static_cast<size_t>(file_end_page - next_page);
            if (pf_pages > 0)
                IssuePrefetch(current_fd_,
                              static_cast<off_t>((next_page - file_start_page) * kPageSize),
                              pf_pages * kPageSize);
        }
    }

    const size_t data_start = 2;   // all pages reserve 2-byte header
    const size_t data_len = kPageSize - 2;
    if (kPageSize < 2) return false;
    for (size_t p = 0; p < num_pages; p++) {
        const uint8_t* page = read_buffer_ + p * kPageSize;
        if (pending_initial_skip_) {
            // Mid-run subset open: the 2-byte page header is the in-page offset
            // of the first record START (0 = pure continuation page). Bytes
            // before it are the tail of a record that started in a preceding
            // (not opened) sstable — the previous partition's responsibility.
            const size_t h = (static_cast<size_t>(page[0]) << 8) | page[1];
            if (h == 0 || h >= kPageSize) continue;  // no record starts here
            pending_initial_skip_ = false;
            logical_buffer_.insert(logical_buffer_.end(), page + h, page + kPageSize);
            continue;
        }
        logical_buffer_.insert(logical_buffer_.end(), page + data_start, page + data_start + data_len);
    }

    global_page_ += num_pages;
    return true;
}

bool SortedRunReader::Next(std::vector<uint8_t>& key, std::vector<uint8_t>& value) {
    key.clear();
    value.clear();
    if (!read_buffer_ || total_pages_ == 0) return false;

    while (true) {
        last_key_spanned_pages_ = false;
        last_value_spanned_pages_ = false;

        if (parse_pos_ >= logical_buffer_.size()) {
            if (global_page_ >= total_pages_) return false;
            // Fully consumed: reset instead of appending after the dead
            // prefix. The mid-record span paths already trim; this bounds the
            // buffer strictly at ~one read chunk in the aligned case too.
            run_stream_offset_ += parse_pos_;
            logical_buffer_.clear();
            parse_pos_ = 0;
            if (!RefillBuffer()) return false;
            continue;
        }

        size_t avail = logical_buffer_.size() - parse_pos_;
        uint32_t key_len = 0;
        size_t key_varint_bytes = 0;
        while (true) {
            avail = logical_buffer_.size() - parse_pos_;
            auto decoded = DecodeVarint(logical_buffer_.data() + parse_pos_, avail);
            key_len = decoded.first;
            key_varint_bytes = decoded.second;
            if (key_varint_bytes != 0) break;
            if (global_page_ >= total_pages_) return false;
            last_key_spanned_pages_ = true;
            if (!RefillBuffer()) return false;
        }
        if (key_len == 0) {
            // Length-0 key: zero padding after a file's final record. Historically
            // only the run's LAST sstable carried padding, so this meant end of
            // run. Partitioned merges also pad each partition's last sstable, so
            // when more files remain the stream RESUMES at the next file's first
            // page; only padding in the final file terminates the run. (Underflow
            // (0,0) never breaks out of the decode loop above — this is a real
            // decoded 0x00.)
            if (current_sst_index_ + 1 < sst_paths_.size()) {
                if (current_fd_ >= 0) {
                    // Padding is reached with pages still left in this file, so
                    // RefillBuffer's tail prefetch can still be outstanding on the
                    // fd about to be closed. Collect it first. A worker blocked in
                    // pread on a closed descriptor is not merely an EBADF: the
                    // number can be reused by another thread's open() and the read
                    // would then land in our buffer from the wrong file.
                    if (pf_valid_) CollectPrefetch();
                    close(current_fd_);
                    current_fd_ = -1;
                }
                current_sst_index_++;
                global_page_ = sst_page_offsets_[current_sst_index_];
                current_fd_ = open(sst_paths_[current_sst_index_].c_str(), kODirectFlags);
                if (current_fd_ < 0) {
                    std::cerr << "[SortedRunReader::Next] sst open(O_DIRECT) failed path=" << sst_paths_[current_sst_index_] << " errno=" << errno << " " << strerror(errno) << std::endl;
                    return false;
                }
                logical_buffer_.clear();
                parse_pos_ = 0;
                run_stream_offset_ = static_cast<size_t>(global_page_) * (kPageSize - 2);
                continue;
            }
            return false;
        }
        last_record_sst_index_ = GetCurrentSstIndex();
        if (log_entries_) {
            size_t key_varint_start = LogicalToFileOffset(run_stream_offset_ + parse_pos_);
            std::cerr << "  key_len_varint stream_pos=" << key_varint_start
                      << " in_page=" << (key_varint_start % kPageSize)
                      << " decoded=" << key_len << " varint_bytes=" << key_varint_bytes
                      << " varint_hex=";
            LogVarintHex(logical_buffer_.data() + parse_pos_, key_varint_bytes);
            std::cerr << std::endl;
        }
        parse_pos_ += key_varint_bytes;
        avail = logical_buffer_.size() - parse_pos_;

        if (log_entries_) {
            size_t key_start = LogicalToFileOffset(run_stream_offset_ + parse_pos_);
            std::cerr << "  key_start stream_pos=" << key_start
                      << " in_page=" << (key_start % kPageSize) << std::endl;
        }
        if (avail < key_len) {
            key.resize(key_len);
            size_t copied = 0;
            while (copied < key_len) {
                if (parse_pos_ >= logical_buffer_.size()) {
                    run_stream_offset_ += parse_pos_;
                    logical_buffer_.erase(logical_buffer_.begin(), logical_buffer_.begin() + static_cast<ptrdiff_t>(parse_pos_));
                    parse_pos_ = 0;
                    if (global_page_ >= total_pages_) return false;
                    last_key_spanned_pages_ = true;
                    if (!RefillBuffer()) return false;
                    continue;
                }
                size_t to_copy = std::min(key_len - copied, logical_buffer_.size() - parse_pos_);
                std::memcpy(key.data() + copied, logical_buffer_.data() + parse_pos_, to_copy);
                copied += to_copy;
                parse_pos_ += to_copy;
            }
        } else {
            key.assign(logical_buffer_.begin() + static_cast<ptrdiff_t>(parse_pos_),
                       logical_buffer_.begin() + static_cast<ptrdiff_t>(parse_pos_ + key_len));
            parse_pos_ += key_len;
        }
        avail = logical_buffer_.size() - parse_pos_;

        uint32_t value_len = 0;
        size_t value_varint_bytes = 0;
        while (true) {
            avail = logical_buffer_.size() - parse_pos_;
            auto decoded = DecodeVarint(logical_buffer_.data() + parse_pos_, avail);
            value_len = decoded.first;
            value_varint_bytes = decoded.second;
            if (value_varint_bytes != 0) break;
            if (global_page_ >= total_pages_) return false;
            last_value_spanned_pages_ = true;
            if (!RefillBuffer()) return false;
        }
        if (log_entries_) {
            size_t value_varint_start = LogicalToFileOffset(run_stream_offset_ + parse_pos_);
            std::cerr << "  value_len_varint stream_pos=" << value_varint_start
                      << " in_page=" << (value_varint_start % kPageSize)
                      << " decoded=" << value_len << " varint_bytes=" << value_varint_bytes
                      << " varint_hex=";
            LogVarintHex(logical_buffer_.data() + parse_pos_, value_varint_bytes);
            std::cerr << std::endl;
        }
        parse_pos_ += value_varint_bytes;
        if (log_entries_) {
            size_t value_start = LogicalToFileOffset(run_stream_offset_ + parse_pos_);
            std::cerr << "  value_start stream_pos=" << value_start
                      << " in_page=" << (value_start % kPageSize) << std::endl;
        }
        avail = logical_buffer_.size() - parse_pos_;

        if (avail < value_len) {
            value.resize(value_len);
            size_t copied = 0;
            while (copied < value_len) {
                if (parse_pos_ >= logical_buffer_.size()) {
                    run_stream_offset_ += parse_pos_;
                    logical_buffer_.erase(logical_buffer_.begin(), logical_buffer_.begin() + static_cast<ptrdiff_t>(parse_pos_));
                    parse_pos_ = 0;
                    if (global_page_ >= total_pages_) return false;
                    last_value_spanned_pages_ = true;
                    if (!RefillBuffer()) return false;
                    continue;
                }
                size_t to_copy = std::min(value_len - copied, logical_buffer_.size() - parse_pos_);
                std::memcpy(value.data() + copied, logical_buffer_.data() + parse_pos_, to_copy);
                copied += to_copy;
                parse_pos_ += to_copy;
            }
        } else {
            value.assign(logical_buffer_.begin() + static_cast<ptrdiff_t>(parse_pos_),
                         logical_buffer_.begin() + static_cast<ptrdiff_t>(parse_pos_ + value_len));
            parse_pos_ += value_len;
        }

        return true;
    }
}

}  // namespace axiom
