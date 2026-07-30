#include "sorted_run_reader.h"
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
                           size_t prefetch_depth) {
    Close();
    if (sst_paths.empty()) {
        std::cerr << "[SortedRunReader::Open] sst_paths empty" << std::endl;
        return false;
    }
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
        std::cerr << "[SortedRunReader::Open] vpmeta open failed path=" << vpmeta_path << " errno=" << errno << " " << strerror(errno) << std::endl;
        return false;
    }
    ssize_t nvp = read(vpfd, vpmeta_.data(), vpmeta_size);
    close(vpfd);
    if (nvp < 0 || static_cast<size_t>(nvp) != vpmeta_size) {
        std::cerr << "[SortedRunReader::Open] vpmeta read size wrong path=" << vpmeta_path << " expected=" << vpmeta_size << " got=" << nvp << " errno=" << errno << std::endl;
        vpmeta_.clear();
        return false;
    }

    void* aligned = nullptr;
    if (posix_memalign(&aligned, kPageSize, kReadChunkBytes) != 0) {
        std::cerr << "[SortedRunReader::Open] posix_memalign failed" << std::endl;
        vpmeta_.clear();
        return false;
    }
    read_buffer_ = static_cast<uint8_t*>(aligned);

    // Ring buffers. A slot that fails to allocate simply lowers the depth --
    // memory pressure degrades prefetch, it never fails the merge.
    pf_depth_ = std::clamp<size_t>(prefetch_depth, 1, kMaxPrefetchDepth);
    for (size_t i = 0; i < pf_depth_; ++i) {
        void* slot_buf = nullptr;
        if (posix_memalign(&slot_buf, kPageSize, kReadChunkBytes) != 0) {
            pf_depth_ = i;
            break;
        }
        pf_slots_[i].buf = static_cast<uint8_t*>(slot_buf);
    }
    pf_head_ = 0;
    pf_count_ = 0;
    pf_next_page_ = 0;

    // Position at start_page. sst_page_offsets_ has one entry per path plus a
    // trailing total, so sstable s spans pages [offsets[s], offsets[s+1]).
    // An out-of-range hint is IGNORED, not clamped. Clamping to the last page
    // would start the stream past records this partition still owns if the hint
    // were ever too large (fence pointers and SstableFirstKey disagreeing by a
    // page would do it); falling back to 0 costs the old scan and nothing else.
    if (start_page >= total_pages_) start_page = 0;
    size_t start_sst = 0;
    for (size_t s = 0; s + 1 < sst_page_offsets_.size(); ++s) {
        if (sst_page_offsets_[s] <= start_page) start_sst = s;
        else break;
    }
    current_sst_index_ = start_sst;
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
        StopPrefetchWorkers();   // releases the ring buffers allocated above
        std::free(read_buffer_);
        read_buffer_ = nullptr;
        vpmeta_.clear();
        return false;
    }

    return true;
}

void SortedRunReader::Close() {
    // ORDER IS LOAD-BEARING: the prefetch workers hold slot buffers and the fd,
    // so they must be stopped before either is released or they pread into freed
    // memory / a closed descriptor.
    StopPrefetchWorkers();
    if (current_fd_ >= 0) {
        close(current_fd_);
        current_fd_ = -1;
    }
    if (read_buffer_) {
        std::free(read_buffer_);
        read_buffer_ = nullptr;
    }
    logical_buffer_.clear();
    parse_pos_ = 0;
    run_stream_offset_ = 0;
    pending_initial_skip_ = false;
    vpmeta_.clear();
    sst_paths_.clear();
    sst_page_offsets_.clear();
    total_pages_ = 0;
    current_sst_index_ = 0;
    global_page_ = 0;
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

// NOTE (measured, do not re-try): quartering each 1MB chunk read into 4
// concurrent 256KB preads did NOT move refill (6.6s vs 6.8s on the deep-merge
// body). READ THE SCOPE OF THAT RESULT CAREFULLY -- it changed request SIZE at
// constant PIPELINE DEPTH: the consumer still waited for the whole chunk before
// parsing, so one chunk-time of latency stayed on the critical path either way.
// It says splitting a chunk is pointless. It does NOT say the cursor is
// queue-depth-limited-proof, and the earlier conclusion drawn from it ("the
// cursor is not queue-depth-limited") was wrong: refill is 81% of a deep body,
// which is a duty cycle, and duty cycle only responds to depth. See the ring.

void SortedRunReader::PrefetchWorkerLoop(size_t slot) {
    PfSlot& me = pf_slots_[slot];
    std::unique_lock<std::mutex> lk(pf_mu_);
    for (;;) {
        pf_cv_.wait(lk, [this, &me]() { return pf_shutdown_ || me.pending; });
        if (pf_shutdown_) return;
        const int fd = me.fd;
        const off_t off = me.off;
        const size_t bytes = me.bytes;
        uint8_t* const dst = me.buf;
        lk.unlock();
        // pread, not lseek+read: the fd's file offset belongs to the consumer and
        // this thread must not disturb it.
        const ssize_t n = pread(fd, dst, bytes, off);
        lk.lock();
        me.n = n;
        me.pending = false;
        me.done = true;
        pf_cv_.notify_all();
    }
}

void SortedRunReader::FillPrefetchRing(int fd, uint64_t file_start_page, uint64_t file_end_page) {
    if (pf_depth_ == 0 || fd < 0) return;
    std::unique_lock<std::mutex> lk(pf_mu_);
    // An empty ring re-anchors on the stream position: after a rollover or a
    // discard, pf_next_page_ from the old file must not be believed.
    if (pf_count_ == 0) pf_next_page_ = global_page_;
    const uint64_t limit = std::min(file_end_page, total_pages_);
    while (pf_count_ < pf_depth_ && pf_next_page_ + kReadChunkPages <= limit) {
        const size_t slot = (pf_head_ + pf_count_) % pf_depth_;
        PfSlot& s = pf_slots_[slot];
        if (s.buf == nullptr || s.pending || s.done) break;   // cannot reuse yet
        s.fd = fd;
        s.off = static_cast<off_t>((pf_next_page_ - file_start_page) * kPageSize);
        s.bytes = kReadChunkBytes;
        s.n = 0;
        s.pending = true;
        if (!s.worker.joinable()) {
            try {
                s.worker = std::thread(&SortedRunReader::PrefetchWorkerLoop, this, slot);
            } catch (const std::system_error&) {
                // A slot left pending with no worker would never be cleared and
                // the next consume would wait forever. Un-issue it and stop
                // filling; the ring runs at whatever depth did start, and the
                // slot is retried on a later fill. pf_depth_ must NOT shrink --
                // the head/count indices are modular in it.
                s.pending = false;
                s.fd = -1;
                s.bytes = 0;
                break;
            }
        }
        pf_next_page_ += kReadChunkPages;
        ++pf_count_;
    }
    pf_cv_.notify_all();
}

ssize_t SortedRunReader::ConsumePrefetchHead(int fd, off_t off, size_t bytes) {
    std::unique_lock<std::mutex> lk(pf_mu_);
    if (pf_count_ == 0) return -1;
    PfSlot& s = pf_slots_[pf_head_];
    if (s.fd != fd || s.off != off || s.bytes != bytes) {
        lk.unlock();
        DrainPrefetchRing();   // stale stream position: start over from the read
        return -1;
    }
    pf_cv_.wait(lk, [&s, this]() { return s.done || pf_shutdown_; });
    if (!s.done) return -1;
    const ssize_t n = s.n;
    std::swap(read_buffer_, s.buf);   // the consumed chunk becomes the parse buffer
    s.done = false;
    s.fd = -1;
    s.bytes = 0;
    pf_head_ = (pf_head_ + 1) % pf_depth_;
    --pf_count_;
    return n;
}

void SortedRunReader::DrainPrefetchRing() {
    std::unique_lock<std::mutex> lk(pf_mu_);
    for (size_t i = 0; i < pf_depth_; ++i) {
        PfSlot& s = pf_slots_[i];
        pf_cv_.wait(lk, [&s, this]() { return !s.pending || pf_shutdown_; });
        s.done = false;
        s.fd = -1;
        s.bytes = 0;
    }
    pf_head_ = 0;
    pf_count_ = 0;
}

void SortedRunReader::StopPrefetchWorkers() {
    DrainPrefetchRing();
    {
        std::lock_guard<std::mutex> lk(pf_mu_);
        pf_shutdown_ = true;
        pf_cv_.notify_all();
    }
    for (size_t i = 0; i < kMaxPrefetchDepth; ++i) {
        if (pf_slots_[i].worker.joinable()) pf_slots_[i].worker.join();
    }
    std::lock_guard<std::mutex> lk(pf_mu_);
    pf_shutdown_ = false;
    for (size_t i = 0; i < kMaxPrefetchDepth; ++i) {
        PfSlot& s = pf_slots_[i];
        if (s.buf) {
            std::free(s.buf);
            s.buf = nullptr;
        }
        s.fd = -1;
        s.off = 0;
        s.bytes = 0;
        s.n = 0;
        s.pending = false;
        s.done = false;
    }
    pf_depth_ = 1;
    pf_head_ = 0;
    pf_count_ = 0;
    pf_next_page_ = 0;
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

    size_t pages_to_read = kReadChunkPages;
    if (global_page_ + pages_to_read > total_pages_) {
        pages_to_read = static_cast<size_t>(total_pages_ - global_page_);
    }
    size_t bytes_to_read = pages_to_read * kPageSize;

    const off_t seek_off = static_cast<off_t>(offset_in_file);
    const uint64_t file_end_page = sst_page_offsets_[current_sst_index_ + 1];

    // Arm the ring before waiting on it, so the chunk needed now is issued
    // together with the D-1 that follow it rather than alone.
    FillPrefetchRing(current_fd_, file_start_page, file_end_page);
    ssize_t n = ConsumePrefetchHead(current_fd_, seek_off, bytes_to_read);
    if (n <= 0) {
        n = pread(current_fd_, read_buffer_, bytes_to_read, seek_off);
    }
    if (n <= 0) {
        if (n == 0 && current_sst_index_ + 1 < sst_paths_.size()) {
            DrainPrefetchRing();   // no worker may hold this fd across the close
            close(current_fd_);
            current_fd_ = -1;
            current_sst_index_++;
            global_page_ = sst_page_offsets_[current_sst_index_];
            current_fd_ = open(sst_paths_[current_sst_index_].c_str(), kODirectFlags);
            if (current_fd_ >= 0) return RefillBuffer();
        }
        return false;
    }

    size_t bytes_read = static_cast<size_t>(n);
    size_t num_pages = bytes_read / kPageSize;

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
    // Re-arm AFTER the position advances: the slot just consumed is free again,
    // and an empty ring anchors on global_page_, so filling any earlier would
    // re-issue the chunk that was just parsed. At depth 1 this is exactly the
    // historical behaviour (one chunk in flight during the parse).
    FillPrefetchRing(current_fd_, file_start_page, file_end_page);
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
                    // Padding was reached with pages still left in this file, so
                    // the ring can hold reads against the fd about to be closed.
                    DrainPrefetchRing();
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
