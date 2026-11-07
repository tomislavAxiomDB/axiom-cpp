#include "sorted_run_reader.h"
#include "record_page.h"
#include "bucket_metadata.h"
#include "storage_io.h"
#include "compaction_read_pipeline.h"
#include "optional_compaction_io.h"
#include "io_account.h"
#include "io_retry.h"
#include "varint.h"
#include "vma_name.h"
#include <fcntl.h>
#include <unistd.h>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <sys/mman.h>
#include <sys/stat.h>
#include <algorithm>
#include <chrono>
#include <iostream>
#include <iomanip>
#include <filesystem>

namespace axiom {

namespace {

constexpr int kODirectFlags = O_RDONLY | O_DIRECT;

static void LogVarintHex(std::ostream& log, const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; i++)
        log << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(p[i]);
    log << std::dec;
}

bool IsCanonicalStreamVarint(const uint8_t* encoded, size_t bytes) {
    // DecodeVarint/Next also accept redundant leading groups. Such input must
    // keep the copying path: compaction historically re-encodes it canonically
    // instead of preserving the original bytes in its output page layout.
    return bytes == 1 ||
        ((encoded[0] & 0x7f) != 0 &&
         (bytes < VARINT_MAX_BYTES || encoded[0] <= 0x8f));
}

}  // namespace

SortedRunReader::~SortedRunReader() {
    Close();
}

bool SortedRunReader::Open(const std::vector<std::string>& sst_paths, const std::string& vpmeta_path,
                           bool skip_leading_partial, uint64_t start_page,
                           bool enable_prefetch,
                           CompactionReadPipeline* read_pipeline,
                           size_t read_chunk_bytes, OptionalCompactionIo* optional_io,
                           uint32_t record_format, uint64_t record_base_seq,
                           uint64_t legacy_sequence, uint32_t page_format, uint32_t checksum_kind,
                           DiagnosticContext diagnostics,
                           const SstableReadExtents* committed_extents,
                           size_t source_sst_begin,
                           IoRetryContext* completion_owner) {
    Close();
    diagnostics_.emplace(diagnostics);
    DiagnosticScope open_diagnostics(diagnostics_->context());
    status_.clear();
    const bool discover_codec = record_format == 0 || page_format == 0;
    SstableReadExtents discovered_extents;
    if (committed_extents == nullptr || discover_codec) {
        const std::filesystem::path path(vpmeta_path);
        const std::string directory = path.has_parent_path() ? path.parent_path().string() : ".";
        const std::string bucket = path.stem().string();
        bool have_metadata = false;
        if (!vpmeta_path.empty()) {
            for (const char* suffix : {".rmeta", ".rmanifest", ".bmeta"}) {
                const std::string metadata_path = directory + "/" + bucket + suffix;
                struct stat info{};
                if (!InjectIoFailure("cmp-metadata-stat") &&
                    axiom::storage::stat(metadata_path.c_str(), &info) == 0) {
                    if (!S_ISREG(info.st_mode)) {
                        status_ = std::make_error_code(std::errc::illegal_byte_sequence);
                        return false;
                    }
                    have_metadata = true;
                    break;
                }
                const int failure = errno ? errno : EIO;
                // A metadata I/O refusal must never downgrade a committed
                // run into the raw-fixture fallback, including explicit codecs.
                if (failure != ENOENT) {
                    status_ = std::error_code(failure, std::system_category());
                    return false;
                }
            }
        }
        if (have_metadata) {
            BucketMetadata metadata;
            status_ = metadata.load_from_disk(directory, bucket);
            if (status_) return false;
            if (discover_codec) {
                record_format = metadata.record_format;
                page_format = metadata.page_format;
                checksum_kind = metadata.checksum_kind;
                record_base_seq = metadata.record_base_seq;
                legacy_sequence = metadata.record_max_seq;
            }
            if (committed_extents == nullptr) {
                status_ = metadata.BuildSstableReadExtents(&discovered_extents);
                if (status_) return false;
                // A caller without an ordinal snapshot may open a contiguous
                // mid-run subset. Match immutable physical IDs, not the first
                // live file or the densely concatenated physical page count.
                source_sst_begin = discovered_extents.size();
                const auto normalized = [](const std::string& name) {
                    return std::filesystem::absolute(name).lexically_normal();
                };
                if (!sst_paths.empty()) {
                    const auto first = normalized(sst_paths.front());
                    for (size_t i = 0; i < discovered_extents.size(); ++i) {
                        if (first == normalized(SstablePath(directory, metadata.bucket_id,
                                discovered_extents[i].sstable_id, metadata.file_number))) {
                            source_sst_begin = i;
                            break;
                        }
                    }
                }
                if (source_sst_begin > discovered_extents.size() ||
                    sst_paths.size() > discovered_extents.size() - source_sst_begin) {
                    status_ = std::make_error_code(std::errc::illegal_byte_sequence);
                    return false;
                }
                for (size_t i = 0; i < sst_paths.size(); ++i) {
                    if (normalized(sst_paths[i]) != normalized(SstablePath(directory, metadata.bucket_id,
                            discovered_extents[source_sst_begin + i].sstable_id, metadata.file_number))) {
                        status_ = std::make_error_code(std::errc::illegal_byte_sequence);
                        return false;
                    }
                }
                committed_extents = &discovered_extents;
            }
        }
    }
    if (record_format == 0) record_format = kLegacyRecordFormat;
    if (page_format == 0) page_format = kLegacyPageFormat;
    if (committed_extents != nullptr &&
        (source_sst_begin > committed_extents->size() ||
         sst_paths.size() > committed_extents->size() - source_sst_begin)) {
        status_ = std::make_error_code(std::errc::illegal_byte_sequence);
        return false;
    }
    if (!ValidRecordPageFormat(page_format, checksum_kind)) {
        status_ = std::make_error_code(std::errc::illegal_byte_sequence);
        return false;
    }
    page_format_ = page_format;
    page_end_ = RecordPageEnd(page_format);
    record_format_ = record_format;
    record_base_seq_ = record_base_seq;
    legacy_sequence_ = legacy_sequence;
    if (record_format != kLegacyRecordFormat && record_format != kTypedRecordFormat) {
        status_ = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
    if (sst_paths.empty()) {
        status_ = std::make_error_code(std::errc::invalid_argument);
        LogDiagnostic(axiom::LogLevel::Info, "reader", [&](std::ostream& log) {
            log << "[SortedRunReader::Open] sst_paths empty" << std::endl;
        });
        return false;
    }
    read_chunk_bytes_ = ResidentBufferBytes(false, read_chunk_bytes);
    if (read_chunk_bytes_ == 0) {
        status_ = std::make_error_code(std::errc::invalid_argument);
        LogDiagnostic(axiom::LogLevel::Error, "reader", [&](std::ostream& log) {
            log << "[SortedRunReader::Open] invalid read chunk size="
                      << read_chunk_bytes << " (must be page-aligned)" << std::endl;
        });
        return false;
    }
    prefetch_enabled_ = enable_prefetch;
    read_pipeline_ = read_pipeline;
    completion_owner_ = completion_owner;
    pending_initial_skip_ = skip_leading_partial;

    sst_paths_ = sst_paths;
    sst_page_offsets_.clear();
    sst_page_offsets_.push_back(0);
    total_pages_ = 0;

    for (size_t i = 0; i < sst_paths.size(); i++) {
        const std::string& path = sst_paths[i];
        struct stat st;
        for (uint64_t attempt = 0;;) {
            if (!InjectIoFailure("cmp-sst-stat") &&
                axiom::storage::stat(path.c_str(), &st) == 0) break;
            const int failure = errno ? errno : EIO;
            if (failure != ENOENT && !IoErrnoIsBug(failure)) {
                IoRetryBackoff("cmp-sst-stat", failure, ++attempt, path.c_str());
                continue;
            }
            LogDiagnostic(axiom::LogLevel::Error, "reader", [&](std::ostream& log) {
                log << "[SortedRunReader::Open] stat failed path=" << path
                    << " errno=" << failure << " " << strerror(failure) << std::endl;
            });
            if (IoErrnoIsBug(failure)) std::abort();
            status_ = std::make_error_code(std::errc::illegal_byte_sequence);
            return false;
        }
        // Each listed path is a required immutable data extent. An empty or
        // nonregular input cannot be treated as an exhausted cursor: doing so
        // would retire its authoritative routes without copying their records.
        if (!S_ISREG(st.st_mode) || st.st_size <= 0 || (st.st_size % kPageSize) != 0) {
            status_ = std::make_error_code(std::errc::illegal_byte_sequence);
            LogDiagnostic(axiom::LogLevel::Info, "reader", [&](std::ostream& log) {
                log << "[SortedRunReader::Open] invalid required SST extent path=" << path
                    << " size=" << st.st_size << " mode=" << st.st_mode
                    << " kPageSize=" << kPageSize << std::endl;
            });
            return false;
        }
        uint64_t pages = static_cast<uint64_t>(st.st_size) / kPageSize;
        if (committed_extents != nullptr &&
            pages < (*committed_extents)[source_sst_begin + i].minimum_pages) {
            status_ = std::make_error_code(std::errc::illegal_byte_sequence);
            LogDiagnostic(LogLevel::Error, "reader", [&](std::ostream& log) {
                log << "[SortedRunReader::Open] truncated committed SST path=" << path
                    << " id=" << (*committed_extents)[source_sst_begin + i].sstable_id
                    << " pages=" << pages << " minimum_pages="
                    << (*committed_extents)[source_sst_begin + i].minimum_pages << std::endl;
            });
            return false;
        }
        total_pages_ += pages;
        sst_page_offsets_.push_back(total_pages_);
    }

    void* aligned = InjectIoFailure("cmp-reader-mmap") ? MAP_FAILED :
        ::mmap(nullptr, read_chunk_bytes_, PROT_READ | PROT_WRITE,
               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (aligned == MAP_FAILED) {
        status_ = std::error_code(errno ? errno : ENOMEM, std::system_category());
        LogDiagnostic(axiom::LogLevel::Error, "reader", [&](std::ostream& log) {
            log << "[SortedRunReader::Open] read-buffer mmap failed" << std::endl;
        });
        return false;
    }
    NameAnonymousVma(aligned, read_chunk_bytes_, "axiom-reader-buffer");
    read_buffer_ = static_cast<uint8_t*>(aligned);
    if (prefetch_enabled_) {
        void* aligned2 = ::mmap(nullptr, read_chunk_bytes_, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (aligned2 != MAP_FAILED) {
            NameAnonymousVma(aligned2, read_chunk_bytes_,
                             "axiom-reader-buffer");
            spare_buffer_ = static_cast<uint8_t*>(aligned2);   // prefetch target
        }
    }

    if (read_pipeline_ != nullptr) {
        // These EXACT two chunks are already charged by ResidentBufferBytes.
        // Fault each page once on its owning range worker, before publishing
        // any read. Discarding and refaulting them on every reuse put page
        // allocation / mmap_lock waits on the sole ring submission AND CQE
        // harvesting thread, starving otherwise independent merge streams.
        // No extra buffer, registration, pin, or retained pool is introduced.
        // Close() still drains the outstanding read before unmapping both.
        for (uint8_t* buffer : {read_buffer_, spare_buffer_}) {
            if (buffer == nullptr) continue;
            volatile uint8_t* const pages = buffer;
            for (size_t offset = 0; offset < read_chunk_bytes_; offset += kPageSize)
                pages[offset] = 0;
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
    payload_bytes_ = 0;
    parse_pos_ = 0;
    discarded_prefix_bytes_ = 0;
    // run_stream_offset_ is the logical byte offset of the buffer start, the same
    // page * payload_per_page relation the sstable-rollover path uses.
    run_stream_offset_ = static_cast<size_t>(start_page) * (page_end_ - 2);
    // Landing mid-run, the first page can hold the tail of a record that started
    // on an earlier page; the page's 2-byte header points at the first fresh
    // record, which is exactly what the leading-partial skip consumes.
    if (start_page > 0) pending_initial_skip_ = true;

    for (uint64_t attempt = 0;;) {
        current_fd_ = InjectIoFailure("cmp-sst-open") ? -1 :
            axiom::storage::open(sst_paths_[current_sst_index_].c_str(), kODirectFlags);
        if (current_fd_ >= 0) break;
        const int failure = errno ? errno : EIO;
        if (failure != ENOENT && !IoErrnoIsBug(failure)) {
            IoRetryBackoff("cmp-sst-open", failure, ++attempt,
                           sst_paths_[current_sst_index_].c_str());
            continue;
        }
        LogDiagnostic(axiom::LogLevel::Error, "reader", [&](std::ostream& log) {
            log << "[SortedRunReader::Open] sst open(O_DIRECT) failed path="
                << sst_paths_[current_sst_index_] << " errno=" << failure
                << " " << strerror(failure) << std::endl;
        });
        if (IoErrnoIsBug(failure)) std::abort();
        status_ = std::make_error_code(std::errc::illegal_byte_sequence);
        (void)::munmap(read_buffer_, read_chunk_bytes_);
        read_buffer_ = nullptr;
        if (spare_buffer_) {
            (void)::munmap(spare_buffer_, read_chunk_bytes_);
            spare_buffer_ = nullptr;
        }
        return false;
    }

    // A cursor owns at most one issued chunk, independent of its spare
    // parsing buffer. Registration adds no memory and is undone after drain.
    current_max_transfer_bytes_ = storage::MaxTransferBytesForPath(sst_paths_[current_sst_index_]);
    if (optional_io) optional_io->Register(read_chunk_bytes_);
    optional_io_ = optional_io;
    return true;
}

void SortedRunReader::Close() {
    // ORDER IS LOAD-BEARING: the prefetch worker holds spare_buffer_ and the fd,
    // so it must be stopped before either is released or it preads into freed
    // memory / a closed descriptor.
    if (read_pipeline_ != nullptr && pf_valid_) (void)CollectPrefetch();
    StopPrefetchWorker();
    if (optional_io_) optional_io_->Unregister(read_chunk_bytes_);
    optional_io_ = nullptr;
    if (current_fd_ >= 0) {
        axiom::storage::close(current_fd_);
        current_fd_ = -1;
    }
    if (read_buffer_) {
        (void)::munmap(read_buffer_, read_chunk_bytes_);
        read_buffer_ = nullptr;
    }
    if (spare_buffer_) {
        (void)::munmap(spare_buffer_, read_chunk_bytes_);
        spare_buffer_ = nullptr;
    }
    pf_fd_ = -1;
    pf_off_ = 0;
    pf_bytes_ = 0;
    pf_max_transfer_bytes_ = 0;
    current_max_transfer_bytes_ = 0;
    pf_token_ = 0;
    read_pipeline_ = nullptr;
    completion_owner_ = nullptr;
    payload_bytes_ = 0;
    parse_pos_ = 0;
    discarded_prefix_bytes_ = 0;
    run_stream_offset_ = 0;
    read_chunk_bytes_ = 0;
    record_view_outstanding_ = false;
    pending_initial_skip_ = false;
    prefetch_enabled_ = true;
    sst_paths_.clear();
    sst_page_offsets_.clear();
    total_pages_ = 0;
    current_sst_index_ = 0;
    global_page_ = 0;
    last_record_sst_index_ = 0;
}

size_t SortedRunReader::LogicalToFileOffset(size_t logical_offset) const {
    const size_t payload_per_page = page_end_ - 2;  // all pages reserve 2-byte header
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
    return SstIndexForLogicalOffset(run_stream_offset_ + parse_pos_);
}

size_t SortedRunReader::SstIndexForLogicalOffset(
    size_t logical_offset) const {
    if (sst_paths_.empty() || sst_page_offsets_.size() <= 1) return 0;
    const uint64_t page_index = RecordPageIndex(logical_offset, page_format_);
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
        DiagnosticScope diagnostics(diagnostics_->context());
        NameCurrentThreadStack();
        std::unique_lock<std::mutex> lk(pf_mu_);
        for (;;) {
            pf_cv_.wait(lk, [this]() { return pf_shutdown_ || pf_inflight_; });
            if (pf_shutdown_) return;
            const int fd = pf_fd_;
            const off_t off = pf_off_;
            const size_t bytes = pf_bytes_;
            const size_t max_transfer_bytes = pf_max_transfer_bytes_;
            uint8_t* const dst = spare_buffer_;
            lk.unlock();
            // pread: no shared file offset, so the consumer can read the same fd
            // concurrently without an lseek race.
            ssize_t n = -1;
            if (fd >= 0 && bytes > 0 && dst != nullptr) {
                auto permit = optional_io_ ? optional_io_->Acquire(bytes)
                                          : OptionalCompactionIo::Permit{};
                IoScope io(IoAccount::kCompactRead, bytes, 1, max_transfer_bytes);
                n = axiom::storage::pread(fd, dst, bytes, off);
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
    pf_max_transfer_bytes_ = current_max_transfer_bytes_;
    pf_n_ = 0;
    pf_inflight_ = true;
    pf_done_ = false;
    pf_valid_ = true;
    if (read_pipeline_ != nullptr) {
        try {
            // CompactRuns' invocation scope encloses every reader and joins
            // every range task. Close drains this token before that scope, fd
            // or spare buffer can die. Standalone null owners stay unbound.
            pf_token_ = completion_owner_
                ? read_pipeline_->SubmitOwned(fd, spare_buffer_, bytes, off,
                                               completion_owner_, optional_io_, pf_max_transfer_bytes_)
                : read_pipeline_->Submit(fd, spare_buffer_, bytes, off,
                                          optional_io_, current_io_retry_context, pf_max_transfer_bytes_);
        } catch (...) {
            // Submit publishes no accepted token on exception. Restore the
            // cursor before its caller unwinds/drains other accepted readers.
            pf_token_ = 0;
            pf_inflight_ = false;
            pf_done_ = false;
            pf_valid_ = false;
            throw;
        }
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
    size_t pages = read_chunk_bytes_ / kPageSize;
    pages = std::min<size_t>(pages, static_cast<size_t>(total_pages_ - global_page_));
    pages = std::min<size_t>(pages, static_cast<size_t>(file_end - global_page_));
    if (pages != 0)
        IssuePrefetch(current_fd_,
                      static_cast<off_t>((global_page_ - file_start) * kPageSize),
                      pages * kPageSize);
}

bool SortedRunReader::RefillBuffer() {
    if (current_io_retry_context != nullptr)
        current_io_retry_context->ThrowIfCompactionStopped();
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

    size_t pages_to_read = read_chunk_bytes_ / kPageSize;
    if (global_page_ + pages_to_read > total_pages_) {
        pages_to_read = static_cast<size_t>(total_pages_ - global_page_);
    }
    // Prefetch clips its request at the current file's physical EOF. Match
    // that same extent here: asking for the remainder of the whole run made
    // an already-prefetched short SST tail fail the exact-match check below,
    // discard that read, and synchronously read the same bytes again.
    pages_to_read = std::min<size_t>(pages_to_read,
        static_cast<size_t>(sst_page_offsets_[current_sst_index_ + 1] - global_page_));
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
        if (n == -EILSEQ) {
            status_ = std::make_error_code(std::errc::illegal_byte_sequence);
            return false;
        }
        if (n > 0) std::swap(read_buffer_, spare_buffer_);
    } else {
        if (pf_valid_ && CollectPrefetch() == -EILSEQ) {
            status_ = std::make_error_code(std::errc::illegal_byte_sequence);
            return false;
        }
        n = -1;
    }
    // A different reader can have latched this joined invocation while the
    // real prefetch above was draining. Do not turn that integrity failure
    // into an ordinary successful synchronous fallback. Close itself only
    // calls the nonthrowing CollectPrefetch and still drains all borrowers.
    if (current_io_retry_context != nullptr)
        current_io_retry_context->ThrowIfCompactionStopped();
    if (!used_prefetch || n <= 0) {
        for (uint64_t attempt = 0;; ) {
            int e_ = 0;
            if (InjectIoFailure("cmp-pread")) {
                e_ = EIO;
            } else {
                auto permit = optional_io_ ? optional_io_->Acquire(bytes_to_read)
                                          : OptionalCompactionIo::Permit{};
                IoScope io(IoAccount::kCompactRead, bytes_to_read, 1, current_max_transfer_bytes_);
                n = axiom::storage::pread(current_fd_, read_buffer_, bytes_to_read, seek_off);
                io.Settle(n);
                if (n >= 0) break;
                e_ = errno ? errno : EIO;
            }
            if (IoErrnoIsBug(e_)) {
                LogDiagnostic(axiom::LogLevel::Error, "reader", [&](std::ostream& log) {
                    log << "[SortedRunReader] FATAL bug-class pread errno=" << e_
                              << " page=" << global_page_ << std::endl;
                });
                std::abort();
            }
            IoRetryBackoff("cmp-pread", e_, ++attempt);
        }
    }
    if (n <= 0) {
        if (n == 0 && current_sst_index_ + 1 < sst_paths_.size() &&
            global_page_ == sst_page_offsets_[current_sst_index_ + 1]) {
            axiom::storage::close(current_fd_);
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
                current_fd_ = axiom::storage::open(sst_paths_[current_sst_index_].c_str(), kODirectFlags);
                if (current_fd_ >= 0) {
                    current_max_transfer_bytes_ = storage::MaxTransferBytesForPath(sst_paths_[current_sst_index_]);
                    break;
                }
                const int e_ = errno ? errno : EIO;
                if (e_ == ENOENT || IoErrnoIsBug(e_)) {
                    LogDiagnostic(axiom::LogLevel::Error, "reader", [&](std::ostream& log) {
                        log << "[SortedRunReader] FATAL: mid-merge input open "
                                  << "errno=" << e_ << " path="
                                  << sst_paths_[current_sst_index_] << std::endl;
                    });
                    if (e_ == ENOENT) {
                        status_ = std::make_error_code(std::errc::illegal_byte_sequence);
                        return false;
                    }
                    std::abort();
                }
                IoRetryBackoff("sst-rollover-open", e_, ++attempt);
            }
            return RefillBuffer();
        }
        // A zero read before this file's recorded end is corruption, including
        // a truncated middle SST: rolling to its successor would silently skip
        // the missing suffix. Returning false without status here previously
        // ended the cursor and dropped its remaining keys from the merge
        // output — while commit still deleted the inputs. Report corruption
        // so the cursor's terminal unwind retains its durable source files.
        LogDiagnostic(axiom::LogLevel::Error, "reader", [&](std::ostream& log) {
            log << "[SortedRunReader] FATAL: unexpected EOF at page " << global_page_
                      << " of " << total_pages_ << " (" << sst_paths_[current_sst_index_]
                      << ")" << std::endl;
        });
        status_ = std::make_error_code(std::errc::illegal_byte_sequence);
        return false;
    }

    // This buffer now owns a freshly read chunk. Any prefix discarded while
    // it held the preceding chunk has been replaced by the direct read.
    discarded_prefix_bytes_ = 0;

    size_t bytes_read = static_cast<size_t>(n);
    if (bytes_read % kPageSize != 0) {
        status_ = std::make_error_code(std::errc::illegal_byte_sequence);
        return false;
    }
    size_t num_pages = bytes_read / kPageSize;

    // Overlap the NEXT chunk's read with parsing this one. Same file only --
    // rollover changes the fd, and a wrong guess would simply be discarded.
    {
        const uint64_t next_page = global_page_ + num_pages;
        const uint64_t file_end_page = sst_page_offsets_[current_sst_index_ + 1];
        if (next_page < total_pages_ && next_page < file_end_page) {
            size_t pf_pages = read_chunk_bytes_ / kPageSize;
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

    constexpr size_t data_start = 2;   // all pages reserve 2-byte header
    size_t payload_out = 0;
    for (size_t p = 0; p < num_pages; p++) {
        uint8_t* page = read_buffer_ + p * kPageSize;
        if (!VerifyRecordPage(page, page_format_)) {
            status_ = std::make_error_code(std::errc::illegal_byte_sequence);
            return false;
        }
        size_t first = data_start;
        if (pending_initial_skip_) {
            // Mid-run subset open: the 2-byte page header is the in-page offset
            // of the first record START (0 = pure continuation page). Bytes
            // before it are the tail of a record that started in a preceding
            // (not opened) sstable — the previous partition's responsibility.
            const size_t h = RecordPageOffset(page, record_format_);
            if (h >= page_end_) {
                status_ = std::make_error_code(std::errc::illegal_byte_sequence);
                return false;
            }
            if (h == 0) continue;  // no record starts here
            pending_initial_skip_ = false;
            // The payload buffer is still empty here. Preserve the physical
            // payload coordinate of the first retained byte so padding skips,
            // SST ownership, and entry logging remain page-exact even when a
            // partition begins after an incoming continuation tail.
            run_stream_offset_ =
                static_cast<size_t>(global_page_ + p) * (page_end_ - 2) +
                (h - 2);
            first = h;
        }
        const size_t kept = page_end_ - first;
        std::memmove(read_buffer_ + payload_out, page + first, kept);
        payload_out += kept;
    }

    payload_bytes_ = payload_out;
    global_page_ += num_pages;
    return true;
}

bool SortedRunReader::EnsurePayload(bool* refilled) {
    while (parse_pos_ >= payload_bytes_) {
        DiscardConsumedBuffer();
        if (global_page_ >= total_pages_) return false;
        run_stream_offset_ += parse_pos_;
        parse_pos_ = 0;
        payload_bytes_ = 0;
        if (!RefillBuffer()) return false;
        if (refilled != nullptr) *refilled = true;
    }
    return true;
}

void SortedRunReader::ReleaseRecordView() noexcept {
    if (!record_view_outstanding_) return;
    record_view_outstanding_ = false;
    DiscardConsumedPrefix();
}

void SortedRunReader::DiscardConsumedPrefix() noexcept {
    // Cooperative readers recycle these admitted pages for direct I/O. Keep
    // them writable/resident so reuse does not force the shared ring owner
    // back into the faulting GUP slow path. Legacy streaming readers retain
    // their progressive RSS release behavior.
    if (read_pipeline_ != nullptr) return;
    if (read_buffer_ == nullptr || parse_pos_ <= discarded_prefix_bytes_)
        return;
    // Retire in 256 KiB batches: four madvise calls per full 1 MiB chunk,
    // while the cursor retains at most one batch of already-consumed pages.
    // parse_pos_ is a logical payload offset inside the compacted buffer, so
    // every byte below it is dead once Next() has copied the complete record.
    constexpr size_t kDiscardQuantumBytes = 256u << 10;
    const size_t discard_to =
        parse_pos_ / kDiscardQuantumBytes * kDiscardQuantumBytes;
    if (discard_to <= discarded_prefix_bytes_) return;
    (void)::madvise(read_buffer_ + discarded_prefix_bytes_,
                    discard_to - discarded_prefix_bytes_, MADV_DONTNEED);
    discarded_prefix_bytes_ = discard_to;
}

void SortedRunReader::DiscardConsumedBuffer() noexcept {
    if (read_pipeline_ != nullptr) return;
    if (read_buffer_ == nullptr) return;
    // The current chunk is exhausted. Drop even its retained tail before the
    // buffer becomes the next prefetch target or is reused by a sync read.
    (void)::madvise(read_buffer_, read_chunk_bytes_, MADV_DONTNEED);
    discarded_prefix_bytes_ = read_chunk_bytes_;
}

bool SortedRunReader::ReadStreamByte(uint8_t* byte, bool* refilled) {
    if (!EnsurePayload(refilled)) return false;
    *byte = read_buffer_[parse_pos_++];
    return true;
}

bool SortedRunReader::ReadStreamVarint(uint32_t* value, uint8_t bytes[5],
                                       size_t* byte_count, bool* refilled) {
    uint32_t decoded = 0;
    for (size_t i = 0; i < VARINT_MAX_BYTES; ++i) {
        uint8_t byte = 0;
        if (!ReadStreamByte(&byte, refilled) || decoded > (UINT32_MAX >> 7)) break;
        bytes[i] = byte;
        decoded = (decoded << 7) | static_cast<uint32_t>(byte & 0x7f);
        if ((byte & 0x80) == 0) {
            *value = decoded;
            *byte_count = i + 1;
            return true;
        }
    }
    status_ = std::make_error_code(std::errc::illegal_byte_sequence);
    return false;
}

bool SortedRunReader::CopyStreamBytes(std::vector<uint8_t>* out, size_t count,
                                      bool* refilled) {
    // A decoded length must fit the remaining immutable run before it can
    // determine an allocation. Most copies fit in the current buffer. For a
    // spanning record, compare page counts without multiplying a potentially
    // large extent total; records may legitimately cross SST boundaries.
    const size_t buffered = payload_bytes_ - parse_pos_;
    if (count > buffered) {
        const size_t missing = count - buffered;
        const size_t payload_per_page = page_end_ - 2;
        const size_t required_pages = missing / payload_per_page +
                                      (missing % payload_per_page != 0);
        if (global_page_ > total_pages_ || required_pages > total_pages_ - global_page_) {
            status_ = std::make_error_code(std::errc::illegal_byte_sequence);
            return false;
        }
    }
    out->resize(count);
    size_t copied = 0;
    while (copied < count) {
        if (!EnsurePayload(refilled)) {
            status_ = std::make_error_code(std::errc::illegal_byte_sequence);
            return false;
        }
        const size_t available = payload_bytes_ - parse_pos_;
        const size_t take = std::min(count - copied, available);
        std::memcpy(out->data() + copied, read_buffer_ + parse_pos_, take);
        parse_pos_ += take;
        copied += take;
    }
    return true;
}

bool SortedRunReader::ReadStreamVarint64(uint64_t* value, bool* refilled) {
    uint64_t decoded = 0;
    for (size_t i = 0; i < 10; ++i) {
        uint8_t byte;
        if (!ReadStreamByte(&byte, refilled) || decoded > (UINT64_MAX >> 7)) break;
        decoded = (decoded << 7) | (byte & 127);
        if ((byte & 128) == 0) { *value = decoded; return true; }
    }
    status_ = std::make_error_code(std::errc::illegal_byte_sequence);
    return false;
}

bool SortedRunReader::Next(std::vector<uint8_t>& key, std::vector<uint8_t>& value) {
    // An advance ends the preceding borrow before a refill or prefix discard
    // can reuse its bytes. Copying callers still own independent vectors.
    ReleaseRecordView();
    key.clear();
    value.clear();
    if (!read_buffer_ || total_pages_ == 0) return false;

    while (true) {
        last_key_spanned_pages_ = false;
        last_value_spanned_pages_ = false;
        last_sequence_ = legacy_sequence_;
        last_type_ = RecordType::kPut;

        if (!EnsurePayload()) return false;

        const size_t record_stream_offset = run_stream_offset_ + parse_pos_;
        uint32_t key_len = 0;
        uint64_t internal_key_len = 0;
        uint8_t key_varint[VARINT_MAX_BYTES]{};
        size_t key_varint_bytes = 0;
        if (record_format_ == kTypedRecordFormat) {
            if (!ReadStreamVarint64(&internal_key_len, &last_key_spanned_pages_)) return false;
            if (internal_key_len > uint64_t{UINT32_MAX} + 1) {
                status_ = std::make_error_code(std::errc::illegal_byte_sequence);
                return false;
            }
            key_len = internal_key_len ? static_cast<uint32_t>(internal_key_len - 1) : 0;
        } else {
            if (!ReadStreamVarint(&key_len, key_varint, &key_varint_bytes,
                                  &last_key_spanned_pages_)) return false;
            internal_key_len = key_len;
        }
        if (internal_key_len == 0) {
            // Canonical SST records never use a length-0 key; zero is the
            // existing tail-padding sentinel. Historically it appeared only
            // after a file's final record. Page-aligned packing may place it
            // after the final complete record on ANY page. Skip exactly the
            // rest of this page's logical payload. At an SST boundary the next
            // refill performs the ordinary fd rollover; at end-of-run it
            // naturally reaches total_pages_. Keeping padding in the logical
            // address space preserves exact SST/progress bookkeeping.
            const size_t kPayloadPerPage = page_end_ - 2;
            const size_t logical_pos = run_stream_offset_ + parse_pos_;
            const size_t in_page = RecordPagePosition(logical_pos, page_format_);
            if (in_page != 0) parse_pos_ += kPayloadPerPage - in_page;
            DiscardConsumedPrefix();
            continue;
        }
        last_record_sst_index_ =
            SstIndexForLogicalOffset(record_stream_offset);
        last_record_page_ = RecordPageIndex(record_stream_offset, page_format_);
        if (log_entries_) {
            size_t key_varint_start = LogicalToFileOffset(record_stream_offset);
            LogDiagnostic(LogLevel::Info, "reader", [&](std::ostream& log) {
                log << "  key_len_varint stream_pos=" << key_varint_start
                          << " in_page=" << (key_varint_start % kPageSize)
                          << " decoded=" << key_len << " varint_bytes=" << key_varint_bytes
                          << " varint_hex=";
                LogVarintHex(log, key_varint, key_varint_bytes);
                log << std::endl;
            });
        }

        if (log_entries_) {
            size_t key_start = LogicalToFileOffset(run_stream_offset_ + parse_pos_);
            LogDiagnostic(axiom::LogLevel::Info, "reader", [&](std::ostream& log) {
                log << "  key_start stream_pos=" << key_start
                          << " in_page=" << (key_start % kPageSize) << std::endl;
            });
        }
        if (!CopyStreamBytes(&key, key_len, &last_key_spanned_pages_))
            return false;

        if (record_format_ == kTypedRecordFormat) {
            uint64_t tag;
            if (!ReadStreamVarint64(&tag, &last_value_spanned_pages_) ||
                !DecodeRecordTag(tag, record_base_seq_, last_sequence_, last_type_)) {
                status_ = std::make_error_code(std::errc::illegal_byte_sequence);
                return false;
            }
        }

        uint32_t value_len = 0;
        uint8_t value_varint[VARINT_MAX_BYTES]{};
        size_t value_varint_bytes = 0;
        if (!ReadStreamVarint(&value_len, value_varint, &value_varint_bytes,
                              &last_value_spanned_pages_))
            return false;
        if (IsDeletion(last_type_) && value_len != 0) {
            status_ = std::make_error_code(std::errc::illegal_byte_sequence);
            return false;
        }
        if (log_entries_) {
            const size_t value_varint_start =
                LogicalToFileOffset(run_stream_offset_ + parse_pos_ -
                                    value_varint_bytes);
            LogDiagnostic(LogLevel::Info, "reader", [&](std::ostream& log) {
                log << "  value_len_varint stream_pos=" << value_varint_start
                          << " in_page=" << (value_varint_start % kPageSize)
                          << " decoded=" << value_len << " varint_bytes=" << value_varint_bytes
                          << " varint_hex=";
                LogVarintHex(log, value_varint, value_varint_bytes);
                log << std::endl;
            });
        }
        if (log_entries_) {
            size_t value_start = LogicalToFileOffset(run_stream_offset_ + parse_pos_);
            LogDiagnostic(axiom::LogLevel::Info, "reader", [&](std::ostream& log) {
                log << "  value_start stream_pos=" << value_start
                          << " in_page=" << (value_start % kPageSize) << std::endl;
            });
        }
        if (!CopyStreamBytes(&value, value_len, &last_value_spanned_pages_))
            return false;

        DiscardConsumedPrefix();
        return true;
    }
}

bool SortedRunReader::NextView(RecordView& view,
                               std::vector<uint8_t>& fallback_key,
                               std::vector<uint8_t>& fallback_value) {
    view = {};
    ReleaseRecordView();
    if (!read_buffer_ || total_pages_ == 0) return false;

    auto copy_record = [&]() {
        // The speculative decode below never changes parse_pos_ for a real
        // record until its entire encoding is known to be contiguous. Thus
        // Next can handle every refill/oversized case from the original start,
        // with its existing framing, logging, and error behavior.
        if (!Next(fallback_key, fallback_value)) return false;
        view.key_data = fallback_key.data();
        view.key_size = fallback_key.size();
        view.value_data = fallback_value.data();
        view.value_size = fallback_value.size();
        view.sequence = last_sequence_;
        view.type = last_type_;
        return true;
    };
    if (log_entries_) return copy_record();

    while (true) {
        last_key_spanned_pages_ = false;
        last_value_spanned_pages_ = false;
        if (!EnsurePayload()) return false;

        const size_t record_start = parse_pos_;
        const auto [internal_key_size, key_varint_size] = DecodeVarint64(
            read_buffer_ + record_start, payload_bytes_ - record_start);
        if (key_varint_size == 0) return copy_record();
        if (internal_key_size == 0) {
            // The view probe decodes up to 64 bits, but legacy keys use the
            // five-byte uint32 framing. An overlong zero must not become clean
            // page padding when the copying reader rejects its encoding.
            if (record_format_ == kLegacyRecordFormat && key_varint_size > VARINT_MAX_BYTES)
                return copy_record();
            // Same zero-tail sentinel as Next: skip one physical page's
            // remaining logical payload, not the rest of the whole chunk.
            parse_pos_ += key_varint_size;
            const size_t kPayloadPerPage = page_end_ - 2;
            const size_t in_page =
                RecordPagePosition(run_stream_offset_ + parse_pos_, page_format_);
            if (in_page != 0) parse_pos_ += kPayloadPerPage - in_page;
            DiscardConsumedPrefix();
            continue;
        }
        if (record_format_ == kLegacyRecordFormat &&
            !IsCanonicalStreamVarint(read_buffer_ + record_start, key_varint_size))
            return copy_record();
        const uint64_t key_size = internal_key_size -
            (record_format_ == kTypedRecordFormat ? 1 : 0);
        if (key_size > UINT32_MAX) return copy_record();
        const size_t key_start = record_start + key_varint_size;
        if (key_size > payload_bytes_ - key_start) return copy_record();
        size_t value_varint_start = key_start + key_size;
        last_sequence_ = legacy_sequence_;
        last_type_ = RecordType::kPut;
        if (record_format_ == kTypedRecordFormat) {
            const auto [tag, bytes] = DecodeVarint64(read_buffer_ + value_varint_start,
                                                    payload_bytes_ - value_varint_start);
            if (bytes == 0 || !DecodeRecordTag(tag, record_base_seq_, last_sequence_, last_type_))
                return copy_record();
            value_varint_start += bytes;
        }
        const auto [value_size, value_varint_size] = DecodeVarint(
            read_buffer_ + value_varint_start,
            payload_bytes_ - value_varint_start);
        if (value_varint_size == 0) return copy_record();
        if (!IsCanonicalStreamVarint(read_buffer_ + value_varint_start,
                                      value_varint_size)) return copy_record();
        const size_t value_start = value_varint_start + value_varint_size;
        if (value_size > payload_bytes_ - value_start) return copy_record();
        if (IsDeletion(last_type_) && value_size != 0) return copy_record();

        last_record_sst_index_ = SstIndexForLogicalOffset(
            run_stream_offset_ + record_start);
        last_record_page_ = RecordPageIndex(run_stream_offset_ + record_start, page_format_);
        parse_pos_ = value_start + value_size;
        view.key_data = read_buffer_ + key_start;
        view.key_size = key_size;
        view.value_data = read_buffer_ + value_start;
        view.value_size = value_size;
        view.encoded_data = read_buffer_ + record_start;
        view.encoded_size = parse_pos_ - record_start;
        view.sequence = last_sequence_;
        view.type = last_type_;
        // Unlike Next(), do not MADV_DONTNEED the just-consumed prefix here:
        // it contains the returned pointers, possibly across a discard quantum.
        record_view_outstanding_ = true;
        return true;
    }
}

}  // namespace axiom
