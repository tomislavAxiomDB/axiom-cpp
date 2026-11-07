#ifndef _GNU_SOURCE
#define _GNU_SOURCE   // O_DIRECT, sync_file_range
#endif
#include "wal.h"
#include "wal_frame.h"
#include "record_format.h"
#include "wal_write_pipeline.h"
#include "storage_io.h"
#include "io_account.h"
#include "varint.h"
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <cstring>
#include <cstdlib>   // posix_memalign, free
#include <algorithm>
#include <limits>

namespace axiom {

// WALBuffer implementation
WALBuffer::WALBuffer(size_t /* num_memtables */)
    : next_memtable_counter(0),
      total_bytes(0),
      num_entries(0) {
    // One flat staging buffer; reserved once, reused across flushes.
    flat.reserve(1u << 20);
}

// WAL implementation
WAL::WAL(const WALConfig& config, DiagnosticContext diagnostics)
    : diagnostics_(diagnostics), config_(config),
      buffer_(config.num_memtables),
      wal_fd_(-1),
      max_transfer_bytes_(storage::MaxTransferBytesForPath(config.wal_file_path)),
      first_sequence_number_(0),
      last_sequence_number_(0),
      header_written_(false) {
    // Open WAL file
    std::error_code error = OpenWALFile();
    if (error) { pipeline_open_error_ = error; RememberError(error); }
}

WAL::~WAL() {
    if (const auto error = Close())
        diagnostics_.Log(LogLevel::Error, "wal", [&](std::ostream& log) {
            log << "[wal] close failed: " << error.message() << '\n';
        });
}

std::error_code WAL::Close() {
    if (closed_) return close_error_;
    try {
        close_error_ = Flush();
        // Never publish a success-looking range over a failed asynchronous write.
        if (!config_.framed && !close_error_ && header_written_ && last_sequence_number_ > 0) {
            close_error_ = WriteFooter();
            if (!close_error_) close_error_ = SyncFile();
        }
    } catch (const std::system_error& error) { close_error_ = error.code(); }
      catch (const std::bad_alloc&) { close_error_ = std::error_code(ENOMEM, std::system_category()); }
    RememberError(close_error_);
    RememberError(CloseWALFile()); // joins every borrowed job even on failure
    close_error_ = RememberError({});
    closed_ = true;
    return close_error_;
}

std::error_code WAL::Append(const uint8_t* key, size_t key_len,
                            const uint8_t* value, size_t value_len,
                            uint64_t sequence_number,
                            uint32_t& memtable_index) {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    memtable_index = buffer_.next_memtable_counter.fetch_add(1) % config_.num_memtables;
    // Synchronous callers keep the historical durability behavior: flushes
    // triggered by this path fsync.
    return RememberError(AppendLocked(key, key_len, value, value_len, sequence_number,
                        /*fsync_on_flush=*/true));
}

std::error_code WAL::AppendRaw(const uint8_t* key, size_t key_len,
                               const uint8_t* value, size_t value_len,
                               uint64_t sequence_number) {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    // Drainer path: size-triggered flushes write() without fsync; the drainer
    // applies the group-fsync interval via FlushRaw(true).
    return RememberError(AppendLocked(key, key_len, value, value_len, sequence_number,
                        /*fsync_on_flush=*/false));
}

std::unique_lock<std::mutex> WAL::BeginBatch() {
    return std::unique_lock<std::mutex>(buffer_.lock);
}

std::error_code WAL::AppendRawBatched(const uint8_t* key, size_t key_len,
                                      const uint8_t* value, size_t value_len,
                                      uint64_t sequence_number) {
    // buffer_.lock is held by the caller's BeginBatch() guard for the whole run.
    return RememberError(AppendLocked(key, key_len, value, value_len, sequence_number,
                        /*fsync_on_flush=*/false));
}

std::error_code WAL::FlushRaw(bool fsync_now) {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    if (RememberError({})) return FlushFlatLocked(fsync_now);
    if (fsync_now) if (auto error = PadFramedBoundary()) return RememberError(error);
    return RememberError(FlushFlatLocked(fsync_now));
}

int WAL::DuplicateFileDescriptor() const {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    if (const int error = stream_error_.load(std::memory_order_acquire)) {
        if (write_pipeline_) (void)write_pipeline_->Drain();
        errno = error; return -1;
    }
    if (pipeline_open_error_) { errno = pipeline_open_error_.value(); return -1; }
    if (wal_fd_ < 0) {
        errno = EBADF;
        return -1;
    }
    if (write_pipeline_) {
        if (const auto error = write_pipeline_->Error()) {
            (void)write_pipeline_->Drain(); errno = error.value(); return -1;
        }
        // The async barrier caller explicitly flushes the serialization buffer
        // first. Reject misuse instead of handing out an fd that omits it.
        if (!buffer_.flat.empty()) { errno = EBUSY; return -1; }
        if (const auto error = write_pipeline_->Flush()) { errno = error.value(); return -1; }
    } else if (!dio_enabled_ && storage::IsPoolFd(wal_fd_) && !buffer_.flat.empty()) {
        errno = EBUSY; return -1;
    }
    return axiom::storage::dup(wal_fd_);
}

WAL::WritePipelineTotals WAL::GetWritePipelineTotals() {
    return WalWritePipeline::Totals();
}

std::shared_ptr<WalWritePipeline> WAL::ReleasePipeline(std::error_code* error) {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    std::error_code ec = RememberError(pipeline_open_error_);
    if (!ec && (dio_enabled_ || !storage::IsPoolFd(wal_fd_))) {
        // Non-pipelined backends keep their synchronous Close(); nothing to hand over.
        if (error) *error = ec;
        return nullptr;
    }
    if (!ec && !buffer_.flat.empty()) {
        // Serialized entries not yet handed to the pipeline: push them now.
        ec = FlushFlatLocked(/*fsync_now=*/false, /*defer_pool_drain=*/true);
    }
    std::shared_ptr<WalWritePipeline> released;
    if (!ec && write_pipeline_) {
        // No device wait here (measured 2026-09-16: Flush() on this path
        // parked all writers behind the ring for every rotation). The footer
        // joins the stream and the unwritten stage bytes go out as a final
        // short block; this file's blocks complete on their own descriptor in
        // pipeline order. Close() only waits for them, fsyncs and closes. The
        // successor adopts the same buffers and threads.
        if (config_.framed) {
            ec = PadFramedBoundary();
            if (!ec) ec = FlushFlatLocked(false, true);
            if (!ec) ec = write_pipeline_->PublishAligned();
        } else if (header_written_ && last_sequence_number_ > 0) {
            uint8_t footer_buf[16];
            EncodeFooter(footer_buf);
            ec = write_pipeline_->Append(footer_buf, sizeof footer_buf);
            if (!ec) footer_in_stream_ = true;
        }
        retired_end_offset_ = write_pipeline_->EndOffset();
        if (!ec) ec = write_pipeline_->Detach();
        retire_pipeline_ = write_pipeline_;
        released = std::move(write_pipeline_);
    } else if (!ec) {
        struct stat info{};
        if (storage::fstat(wal_fd_, &info) != 0) ec = std::error_code(errno, std::system_category());
        else retired_end_offset_ = info.st_size;
        released = std::move(spare_pipeline_);
    }
    if (!ec) pipeline_detached_ = true;
    ec = RememberError(ec);
    if (error) *error = ec;
    return released;
}

void WAL::SetSparePipeline(std::shared_ptr<WalWritePipeline> pipeline) {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    spare_pipeline_ = std::move(pipeline);
}

std::error_code WAL::WaitRetiredBlocksLocked() {
    if (!retire_pipeline_) return std::error_code();
    if (const auto error = retire_pipeline_->WaitFdIdle(wal_fd_)) return error;
    retire_pipeline_.reset();
    return std::error_code();
}

std::error_code WAL::PublishForBarrier(uint64_t* mark, uint64_t* append_end) {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    if (mark) *mark = 0;
    if (append_end) *append_end = 0;
    if (auto error = RememberError(pipeline_open_error_)) return error;
    if (const auto error = PadFramedBoundary()) return RememberError(error);
    if (!dio_enabled_ && storage::IsPoolFd(wal_fd_) && !pipeline_detached_) {
        if (!buffer_.flat.empty()) {
            if (const auto error = FlushFlatLocked(/*fsync_now=*/false, /*defer_pool_drain=*/true))
                return error;
        }
        if (write_pipeline_) {
            if (config_.framed) {
                if (const auto error = write_pipeline_->PublishAligned()) return RememberError(error);
            } else if (write_pipeline_->Outstanding() == 0) {
                if (const auto error = write_pipeline_->PublishStaged()) return RememberError(error);
            }
            if (mark) *mark = write_pipeline_->Mark();
            if (append_end && config_.framed)
                *append_end = static_cast<uint64_t>(write_pipeline_->EndOffset());
        }
        return std::error_code();
    }
    return FlushFlatLocked(/*fsync_now=*/false);
}

int WAL::DuplicateFileDescriptorNoDrain() const {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    if (const int error = stream_error_.load(std::memory_order_acquire)) { errno = error; return -1; }
    if (pipeline_open_error_) { errno = pipeline_open_error_.value(); return -1; }
    if (wal_fd_ < 0) { errno = EBADF; return -1; }
    if (write_pipeline_) {
        if (const auto error = write_pipeline_->Error()) { errno = error.value(); return -1; }
        if (!buffer_.flat.empty()) { errno = EBUSY; return -1; }
    } else if (!dio_enabled_ && storage::IsPoolFd(wal_fd_) && !buffer_.flat.empty()) {
        errno = EBUSY; return -1;
    }
    return axiom::storage::dup(wal_fd_);
}

std::error_code WAL::Flush() {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    if (RememberError({})) return FlushFlatLocked(/*fsync_now=*/true);
    if (auto error = PadFramedBoundary()) return RememberError(error);
    return RememberError(FlushFlatLocked(/*fsync_now=*/true));
}

std::error_code WAL::PadFramedBoundary() {
    if (!config_.framed || pipeline_detached_ || !header_written_) return {};
    const size_t padding = (wal_frame::kPage - stream_bytes_ % wal_frame::kPage) % wal_frame::kPage;
    const size_t old = buffer_.flat.size();
    buffer_.flat.resize(old + padding);
    if (padding) std::memset(buffer_.flat.data() + old, 0, padding);
    stream_bytes_ += padding;
    buffer_.total_bytes = buffer_.flat.size();
    return {};
}

std::error_code WAL::AppendFrameFragment(const uint8_t* bytes, size_t size,
                                         uint64_t first, uint64_t last, bool final) {
    if (auto error = RememberError({})) return error;
    if (!config_.framed || closed_) return std::make_error_code(std::errc::invalid_argument);
    if (!header_written_) {
        if (auto error = WriteHeader(first)) return RememberError(error);
        first_sequence_number_ = first; header_written_ = true;
    }
    const size_t old = buffer_.flat.size();
    buffer_.flat.resize(old + size);
    if (size) std::memcpy(buffer_.flat.data() + old, bytes, size);
    stream_bytes_ += size;
    buffer_.total_bytes = buffer_.flat.size();
    if (final) { ++buffer_.num_entries; last_sequence_number_ = std::max(last_sequence_number_, last); }
    if (buffer_.total_bytes >= config_.max_bytes_threshold ||
        buffer_.num_entries >= config_.max_entries_threshold)
        return RememberError(FlushFlatLocked(false, true));
    return {};
}

size_t WAL::GetBufferedEntries() const {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    return buffer_.num_entries;
}

size_t WAL::GetBufferedBytes() const {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    return buffer_.total_bytes + (write_pipeline_ ? write_pipeline_->BufferedBytes() : 0);
}

std::error_code WAL::AppendLocked(const uint8_t* key, size_t key_len,
                                  const uint8_t* value, size_t value_len,
                                  uint64_t sequence_number, bool fsync_on_flush) {
    if (auto error = RememberError({})) return error;
    // Keep the existing 8-byte field and buffered pipeline. Typed records use
    // its high byte for kind; file range metadata always contains plain seqs.
    const uint64_t logical_sequence = RecordSequence(sequence_number);
    const RecordType type = RecordKind(sequence_number);
    if (static_cast<uint8_t>(type) > 3 || (IsDeletion(type) && value_len != 0))
        return std::make_error_code(std::errc::invalid_argument);
    if (closed_) return std::error_code(EBADF, std::system_category());
    if (pipeline_open_error_) return pipeline_open_error_;
    if (write_pipeline_) {
        if (const auto error = write_pipeline_->Error()) return error;
    }
    // Header carries the first sequence number; write it lazily on first entry.
    if (!header_written_) {
        std::error_code error = WriteHeader(logical_sequence);
        if (error) {
            if (!dio_enabled_ && storage::IsPoolFd(wal_fd_)) pipeline_open_error_ = error;
            return error;
        }
        first_sequence_number_ = logical_sequence;
        header_written_ = true;
    }

    // Serialize in place (wire format v2, see header comment): explicit 8-byte
    // seq, then varint-framed key and value. Grow the byte buffer once and fill
    // the resulting uninitialized span directly. WALByteBuffer deliberately
    // avoids std::vector<uint8_t>'s value-initializing memset: every byte in the
    // span is overwritten below before the buffer can be flushed.
    if (key_len > std::numeric_limits<uint32_t>::max() ||
        value_len > std::numeric_limits<uint32_t>::max()) {
        return std::error_code(EOVERFLOW, std::system_category());
    }
    const auto encoded_key_len = static_cast<uint32_t>(key_len);
    const auto encoded_value_len = static_cast<uint32_t>(value_len);
    const size_t key_len_bytes = VarintSize(encoded_key_len);
    const size_t value_len_bytes = VarintSize(encoded_value_len);
    constexpr size_t sequence_bytes = sizeof(uint64_t);
    if (key_len > std::numeric_limits<size_t>::max() - sequence_bytes -
                      key_len_bytes - value_len_bytes ||
        value_len > std::numeric_limits<size_t>::max() - sequence_bytes -
                        key_len_bytes - value_len_bytes - key_len) {
        return std::error_code(EOVERFLOW, std::system_category());
    }
    const size_t entry_bytes = sequence_bytes + key_len_bytes + key_len +
                               value_len_bytes + value_len;
    auto& flat = buffer_.flat;
    const size_t old_size = flat.size();
    const size_t framing = config_.framed ? wal_frame::kHeader + wal_frame::kTrailer : 0;
    if (framing > flat.max_size() - old_size || entry_bytes > flat.max_size() - old_size - framing) {
        return std::error_code(EOVERFLOW, std::system_category());
    }
    flat.resize(old_size + entry_bytes + framing);
    uint8_t* out = flat.data() + old_size;
    if (config_.framed) {
        const auto header = wal_frame::Header(wal_frame::kPointMagic, entry_bytes, logical_sequence);
        std::memcpy(out, header.data(), header.size()); out += header.size();
    }
    uint8_t* payload = out;
    for (size_t i = 0; i < sequence_bytes; ++i) {
        *out++ = static_cast<uint8_t>(sequence_number >> (8 * i));
    }
    out += EncodeVarint(out, key_len_bytes, encoded_key_len);
    if (key_len != 0) {
        std::memcpy(out, key, key_len);
        out += key_len;
    }
    out += EncodeVarint(out, value_len_bytes, encoded_value_len);
    if (value_len != 0) {
        std::memcpy(out, value, value_len);
    }
    if (config_.framed) {
        wal_frame::Store64(payload + entry_bytes, wal_frame::Checksum(payload, entry_bytes));
        stream_bytes_ += entry_bytes + framing;
    }

    buffer_.total_bytes = flat.size();
    buffer_.num_entries++;
    // Footer reports the RANGE of sequence numbers: entries may be slightly
    // out of order in the file (decoupled writers), so track the max.
    if (logical_sequence > last_sequence_number_) {
        last_sequence_number_ = logical_sequence;
    }

    if (buffer_.total_bytes >= config_.max_bytes_threshold ||
        buffer_.num_entries >= config_.max_entries_threshold) {
        if (fsync_on_flush) if (auto error = PadFramedBoundary()) return error;
        return FlushFlatLocked(fsync_on_flush, /*defer_pool_drain=*/!fsync_on_flush);
    }
    return std::error_code();
}

// Append through the O_DIRECT fd. Maintains dio_pos_ (start of the current partial
// block) and dio_tail_ (bytes already in it). Every pwrite is block-aligned in offset
// and length; the trailing partial block is written PADDED and dio_pos_ is not advanced
// past it, so the next call rewrites that block with more data. At most one block is
// rewritten per call, and the padding is inert because nothing replays WAL entries.
std::error_code WAL::DioAppend(const uint8_t* data, size_t len) {
    if (len == 0) return std::error_code();
    const size_t total = dio_tail_.size() + len;
    // Round up so the final partial block is covered by the same write.
    const size_t need = ((total + kDioBlock - 1) / kDioBlock) * kDioBlock;
    if (need > dio_buf_cap_) {
        void* p = nullptr;
        if (posix_memalign(&p, kDioBlock, need) != 0 || p == nullptr) {
            return std::error_code(ENOMEM, std::system_category());
        }
        std::free(dio_buf_);
        dio_buf_ = static_cast<uint8_t*>(p);
        dio_buf_cap_ = need;
    }
    if (!dio_tail_.empty())
        std::memcpy(dio_buf_, dio_tail_.data(), dio_tail_.size());
    std::memcpy(dio_buf_ + dio_tail_.size(), data, len);
    // Zero the padding so the tail block has deterministic content.
    if (need > total) std::memset(dio_buf_ + total, 0, need - total);

    size_t off = 0;
    while (off < need) {
        ssize_t w;
        {
            IoScope io(IoAccount::kWalWrite, need - off, 1, max_transfer_bytes_);
            w = axiom::storage::pwrite(wal_fd_, dio_buf_ + off, need - off,
                       dio_pos_ + static_cast<off_t>(off));
            io.Settle(w);
        }
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return std::error_code(w < 0 ? errno : EIO, std::system_category());
        off += static_cast<size_t>(w);
    }
    // Advance only past COMPLETE blocks; carry the remainder as the new tail.
    const size_t full = (total / kDioBlock) * kDioBlock;
    dio_pos_ += static_cast<off_t>(full);
    dio_tail_.assign(dio_buf_ + full, dio_buf_ + total);
    return std::error_code();
}

std::error_code WAL::SyncFile() {
    if (pipeline_open_error_) return pipeline_open_error_;
    if (write_pipeline_) {
        if (config_.framed) {
            if (const auto error = write_pipeline_->PublishAligned()) return error;
            if (const auto error = write_pipeline_->Drain()) return error;
        } else if (const auto error = write_pipeline_->Flush()) return error;
    }
    int rc;
    int sync_errno = 0;
    {
        IoScope io(IoAccount::kWalFsync, 0);
        rc = axiom::storage::fsync(wal_fd_);
        if (rc != 0) sync_errno = errno;
        io.Settle(0);
    }
    if (rc != 0 && write_pipeline_) return write_pipeline_->Remember(sync_errno);
    return rc == 0 ? std::error_code()
                   : std::error_code(sync_errno, std::system_category());
}

std::error_code WAL::EnsureWritePipelineLocked() {
    if (pipeline_open_error_) return pipeline_open_error_;
    if (write_pipeline_) return write_pipeline_->Error();
    if (pipeline_detached_) return std::error_code(EBADF, std::system_category());
    if (spare_pipeline_) {
        // Reuse the previous file's buffers and workers: one pipeline exists
        // per drainer, never one per file. Its previous file's blocks may
        // still be in flight; they complete on their own descriptor.
        if (const auto error = spare_pipeline_->AdoptFile(wal_fd_, max_transfer_bytes_)) {
            pipeline_open_error_ = error;
            return error;
        }
        write_pipeline_ = std::move(spare_pipeline_);
        return write_pipeline_->Error();
    }
    try { write_pipeline_ = std::make_shared<WalWritePipeline>(wal_fd_, max_transfer_bytes_); }
    catch (const std::system_error& e) { pipeline_open_error_ = e.code(); }
    catch (const std::bad_alloc&) { pipeline_open_error_ = std::error_code(ENOMEM, std::system_category()); }
    return pipeline_open_error_;
}

std::error_code WAL::FlushFlatLocked(bool fsync_now, bool defer_pool_drain) {
    if (const auto error = RememberError({})) {
        // Preserve explicit-boundary lifetime drains without submitting or
        // retrying any ambiguous serialization bytes. The drainer's deferred
        // append path returns promptly so it can reclaim reserved ring cells.
        if (!defer_pool_drain || fsync_now) {
            if (write_pipeline_) (void)write_pipeline_->Drain();
            if (retire_pipeline_ && wal_fd_ >= 0) (void)retire_pipeline_->WaitFdIdle(wal_fd_);
        }
        return error;
    }
    try { return RememberError(FlushFlatImpl(fsync_now, defer_pool_drain)); }
    catch (const std::system_error& error) { return RememberError(error.code()); }
    catch (const std::bad_alloc&) { return RememberError(std::error_code(ENOMEM, std::system_category())); }
}

std::error_code WAL::FlushFlatImpl(bool fsync_now, bool defer_pool_drain) {
    if (pipeline_open_error_) return pipeline_open_error_;
    if (write_pipeline_ && write_pipeline_->Error()) {
        return defer_pool_drain && !fsync_now ? write_pipeline_->Error() : write_pipeline_->Drain();
    }
    if (!dio_enabled_ && storage::IsPoolFd(wal_fd_) && pipeline_detached_) {
        if (!buffer_.flat.empty()) return std::error_code(EBUSY, std::system_category());
        if (const auto error = WaitRetiredBlocksLocked()) return error;
        return fsync_now && wal_fd_ >= 0 ? SyncFile() : std::error_code();
    }
    if (!dio_enabled_ && storage::IsPoolFd(wal_fd_) &&
        (write_pipeline_ || !buffer_.flat.empty())) {
        if (const auto error = EnsureWritePipelineLocked()) {
            if (write_pipeline_ && (!defer_pool_drain || fsync_now)) write_pipeline_->Drain();
            return error;
        }
        if (!buffer_.flat.empty()) {
            if (const auto error = write_pipeline_->Append(buffer_.flat.data(), buffer_.flat.size())) {
                // An asynchronous failure can race the entry check above.
                // Explicit boundaries still wait for all previously owned jobs.
                if (!defer_pool_drain || fsync_now) write_pipeline_->Drain();
                return error;
            }
            // Ownership has moved to bounded stage/job buffers. Do not retain
            // a retry copy that could append these bytes a second time.
            buffer_.flat.clear(); buffer_.total_bytes = 0; buffer_.num_entries = 0;
        }
        if (!defer_pool_drain || fsync_now) {
            if (config_.framed) {
                if (const auto error = write_pipeline_->PublishAligned()) return error;
                if (const auto error = write_pipeline_->Drain()) return error;
            } else if (const auto error = write_pipeline_->Flush()) return error;
        }
        return fsync_now ? SyncFile() : write_pipeline_->Error();
    }
    if (buffer_.flat.empty()) {
        if (fsync_now && wal_fd_ >= 0) return SyncFile();
        return std::error_code();
    }
    if (wal_fd_ < 0) {
        std::error_code error = OpenWALFile();
        if (error) {
            return error;
        }
    }
    if (dio_enabled_) {
        // O_DIRECT path: aligned, offset-tracked, partial tail rewritten next flush.
        const std::error_code de = DioAppend(buffer_.flat.data(), buffer_.flat.size());
        if (de) return de;
    } else {
    size_t off = 0;
    while (off < buffer_.flat.size()) {
        ssize_t written;
        {
            IoScope io(IoAccount::kWalWrite, buffer_.flat.size() - off, 1, max_transfer_bytes_);
            written = axiom::storage::write(wal_fd_, buffer_.flat.data() + off, buffer_.flat.size() - off);
            io.Settle(written);
        }
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return std::error_code(written < 0 ? errno : EIO, std::system_category());
        off += static_cast<size_t>(written);
    }
    }
    // WRITEBACK SMOOTHING (AXIOM_WAL_SFR=1, default OFF).
    //
    // WHY. This WAL is the ONLY buffered writer in the system -- wal.cpp's open() has no
    // O_DIRECT, while flush.cpp:120 and compaction.cpp:315 do -- so its bytes sit in the
    // page cache and are pushed out in a BURST when fsync forces them. Measured with fio
    // on this device, foreground 4KiB O_DIRECT reads x8 qd1:
    //     + 398.5 MiB/s of O_DIRECT 256K writes ->  93,089 iops (-5.0%),  p50  65us
    //     + 300.0 MiB/s of BUFFERED 64K writes  ->  50,995 iops (-47.9%), p50 105us
    // i.e. buffered writeback costs 156.6 reads/s per MiB/s against O_DIRECT's 12.2 --
    // 12.8x more hostile per byte. At our 195-264 MiB/s WAL rate that predicts ~41k reads/s
    // lost, against ~31k observed (87,229 at rest -> 56,352 under load, zero compaction
    // reads in flight either way).
    //
    // sync_file_range(SYNC_FILE_RANGE_WRITE) STARTS writeback for the range just written
    // and does NOT wait, so the dirty set is drained continuously instead of accumulating
    // until fsync. It changes neither the buffering nor the fsync semantics, and it does
    // not put a synchronous device write on Put's path -- which is why this is the first
    // thing to try, ahead of making the WAL O_DIRECT (that needs aligned buffers and turns
    // small appends synchronous, on the Put latency path).
    //
    // NOT A REPEAT: earlier WAL experiments varied the FSYNC INTERVAL
    // (AXIOM_WAL_FSYNC_MS). This changes the writeback BURST SHAPE, a different axis and
    // the one that differs from fio.
    //
    // Best-effort: sync_file_range failing is not a correctness problem (fsync still
    // provides durability), so the error is deliberately ignored rather than propagated.
    static const bool sfr = [] {
        const char* e = std::getenv("AXIOM_WAL_SFR");
        return e && e[0] == '1';
    }();
    if (sfr && !dio_enabled_ && !buffer_.flat.empty()) {
        const off_t end = axiom::storage::lseek(wal_fd_, 0, SEEK_CUR);
        if (end >= static_cast<off_t>(buffer_.flat.size())) {
            axiom::storage::sync_file_range(wal_fd_, end - static_cast<off_t>(buffer_.flat.size()),
                            static_cast<off_t>(buffer_.flat.size()),
                            SYNC_FILE_RANGE_WRITE);
        }
    }
    if (fsync_now) {
        const std::error_code sync_error = SyncFile();
        if (sync_error) return sync_error;
    }
    buffer_.flat.clear();
    buffer_.total_bytes = 0;
    buffer_.num_entries = 0;
    return std::error_code();
}

std::error_code WAL::WriteHeader(uint64_t first_sequence_number) {
    if (config_.framed) {
        std::array<uint8_t, wal_frame::kPage> page{};
        const auto header = wal_frame::Header(wal_frame::kFileMagic, wal_frame::kPage, first_sequence_number);
        std::copy(header.begin(), header.end(), page.begin());
        const int target = dio_enabled_ ? meta_fd_ : wal_fd_;
        size_t done = 0;
        while (done < page.size()) {
            const auto n = storage::write(target, page.data() + done, page.size() - done);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return std::error_code(n < 0 ? errno : EIO, std::system_category());
            done += n;
        }
        if (dio_enabled_) dio_pos_ = wal_frame::kPage;
        return {};
    }
    // Write first sequence number as fixed 8-byte little-endian header
    uint8_t seq_buf[8];
    seq_buf[0] = static_cast<uint8_t>(first_sequence_number & 0xFF);
    seq_buf[1] = static_cast<uint8_t>((first_sequence_number >> 8) & 0xFF);
    seq_buf[2] = static_cast<uint8_t>((first_sequence_number >> 16) & 0xFF);
    seq_buf[3] = static_cast<uint8_t>((first_sequence_number >> 24) & 0xFF);
    seq_buf[4] = static_cast<uint8_t>((first_sequence_number >> 32) & 0xFF);
    seq_buf[5] = static_cast<uint8_t>((first_sequence_number >> 40) & 0xFF);
    seq_buf[6] = static_cast<uint8_t>((first_sequence_number >> 48) & 0xFF);
    seq_buf[7] = static_cast<uint8_t>((first_sequence_number >> 56) & 0xFF);
    
    if (dio_enabled_) {
        // O_DIRECT cannot write 8 unaligned bytes. Use the plain metadata fd, and
        // reserve ALL of block 0 for the header so the data stream that follows starts
        // at kDioBlock and every bulk write is aligned in offset and length.
        if (meta_fd_ < 0) return std::error_code(EBADF, std::system_category());
        if (axiom::storage::pwrite(meta_fd_, seq_buf, 8, 0) != 8) {
            return std::error_code(errno, std::system_category());
        }
        // Materialise the rest of block 0 as zeros so the file has no hole and the
        // first O_DIRECT write at kDioBlock does not extend past a sparse gap.
        static const uint8_t zeros[kDioBlock] = {0};
        if (axiom::storage::pwrite(meta_fd_, zeros, kDioBlock - 8, 8) !=
            static_cast<ssize_t>(kDioBlock - 8)) {
            return std::error_code(errno, std::system_category());
        }
        dio_pos_ = static_cast<off_t>(kDioBlock);
        dio_tail_.clear();
        return std::error_code();
    }
    ssize_t written = axiom::storage::write(wal_fd_, seq_buf, 8);
    if (written != 8) {
        return std::error_code(errno, std::system_category());
    }

    return std::error_code();
}

std::error_code WAL::OpenWALFile() {
    if (wal_fd_ >= 0) {
        return std::error_code();  // Already open
    }
    
    // O_DIRECT mode: the WAL is the only buffered writer left, and buffered writeback
    // costs 12.8x more foreground read throughput per byte than O_DIRECT (156.6 vs 12.2
    // reads/s per MiB/s, measured). Default OFF -- unset is byte-identical to before.
    dio_enabled_ = [] {
        const char* e = std::getenv("AXIOM_WAL_DIRECT");
        return e && e[0] == '1';
    }();
    const int dio_flag = dio_enabled_ ? O_DIRECT : 0;
    // Check if file exists to determine if we need to write header
    // Use O_CREAT | O_EXCL to detect new file, fall back to append if exists
    // NOTE: no O_APPEND in O_DIRECT mode -- DioAppend pwrites at explicit aligned
    // offsets, and O_APPEND would force every write to the end and defeat the
    // partial-tail rewrite.
    wal_fd_ = axiom::storage::open(config_.wal_file_path.c_str(),
                   O_WRONLY | O_CREAT | O_EXCL | dio_flag, 0644);
    if (wal_fd_ >= 0 && dio_enabled_) {
        // Plain fd for the 8-byte header ops, which cannot meet O_DIRECT alignment.
        meta_fd_ = axiom::storage::open(config_.wal_file_path.c_str(), O_WRONLY, 0644);
        if (meta_fd_ < 0) return std::error_code(errno, std::system_category());
    }
    if (wal_fd_ < 0) {
        if (errno == EEXIST) {
            // File exists, open in append mode and read header
            wal_fd_ = axiom::storage::open(config_.wal_file_path.c_str(),
                           O_RDWR | (dio_enabled_ ? 0 : O_APPEND) | dio_flag, 0644);
            if (wal_fd_ < 0) {
                return std::error_code(errno, std::system_category());
            }
            if (dio_enabled_ && meta_fd_ < 0) {
                meta_fd_ = axiom::storage::open(config_.wal_file_path.c_str(), O_RDWR, 0644);
                if (meta_fd_ < 0) return std::error_code(errno, std::system_category());
            }
            if (config_.framed) {
                struct stat info{};
                if (storage::fstat(wal_fd_, &info) != 0) return std::error_code(errno, std::system_category());
                // Restart replays retained segments and allocates a new name.
                // Appending to a retained segment would mix recovery histories.
                if (info.st_size != 0) return std::error_code(EEXIST, std::system_category());
            }
            // Read existing header to get first_sequence_number.
            // Via meta_fd_ under O_DIRECT: an 8-byte pread on the direct fd is EINVAL.
            uint8_t seq_buf[8];
            ssize_t read_bytes = axiom::storage::pread(dio_enabled_ ? meta_fd_ : wal_fd_, seq_buf, 8, 0);
            if (read_bytes == 8) {
                first_sequence_number_ = static_cast<uint64_t>(seq_buf[0]) |
                                        (static_cast<uint64_t>(seq_buf[1]) << 8) |
                                        (static_cast<uint64_t>(seq_buf[2]) << 16) |
                                        (static_cast<uint64_t>(seq_buf[3]) << 24) |
                                        (static_cast<uint64_t>(seq_buf[4]) << 32) |
                                        (static_cast<uint64_t>(seq_buf[5]) << 40) |
                                        (static_cast<uint64_t>(seq_buf[6]) << 48) |
                                        (static_cast<uint64_t>(seq_buf[7]) << 56);
                header_written_ = true;
                // TODO: Determine last_sequence_number by reading file or tracking separately
            }
        } else {
            return std::error_code(errno, std::system_category());
        }
    }
    // If new file, header will be written on first Append
    if (!dio_enabled_ && storage::IsPoolFd(wal_fd_)) {
        // Only virtual pool descriptors change flags. Explicit-offset jobs
        // cannot use O_APPEND, and a reopened partial page needs pread access.
        const int old = wal_fd_;
        const int reopened = storage::open(config_.wal_file_path.c_str(), O_RDWR | O_CLOEXEC);
        if (reopened < 0) {
            const int error = errno; storage::close(old); wal_fd_ = -1;
            pipeline_open_error_ = std::error_code(error, std::system_category());
            return pipeline_open_error_;
        }
        wal_fd_ = reopened;
        if (storage::close(old) != 0 || storage::lseek(wal_fd_, 0, SEEK_END) < 0) {
            const int error = errno; storage::close(wal_fd_); wal_fd_ = -1;
            pipeline_open_error_ = std::error_code(error, std::system_category());
            return pipeline_open_error_;
        }
    }
    
    return std::error_code();
}

std::pair<uint64_t, uint64_t> WAL::GetSequenceNumberRange() const {
    return {first_sequence_number_, last_sequence_number_};
}

std::error_code WAL::WriteFooter() {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    if (const auto error = RememberError({})) return error;
    if (config_.framed) return {};
    if (pipeline_open_error_) return pipeline_open_error_;
    if (write_pipeline_) {
        if (write_pipeline_->Error()) return write_pipeline_->Drain();
    }
    if (wal_fd_ < 0) {
        return std::error_code(EINVAL, std::system_category());
    }
    
    // Fixed 16-byte little-endian footer: [first_seq (8)] [last_seq (8)]
    uint8_t footer_buf[16];
    EncodeFooter(footer_buf);

    if (!dio_enabled_ && storage::IsPoolFd(wal_fd_) && pipeline_detached_) {
        // Pipeline handed to the successor file. Normally the footer already
        // travelled in the stream (ReleasePipeline); otherwise the data ended
        // at retired_end_offset_ and the footer goes there directly.
        if (!buffer_.flat.empty()) return std::error_code(EBUSY, std::system_category());
        if (const auto error = WaitRetiredBlocksLocked()) return error;
        if (footer_in_stream_) return std::error_code();
        size_t done = 0;
        while (done < 16) {
            const ssize_t written = axiom::storage::pwrite(
                wal_fd_, footer_buf + done, 16 - done, retired_end_offset_ + static_cast<off_t>(done));
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) return std::error_code(written < 0 ? errno : EIO, std::system_category());
            done += static_cast<size_t>(written);
        }
        return std::error_code();
    }
    if (!dio_enabled_ && storage::IsPoolFd(wal_fd_)) {
        if (const auto error = FlushFlatLocked(/*fsync_now=*/false)) return error;
        if (const auto error = EnsureWritePipelineLocked()) return error;
        if (const auto error = write_pipeline_->Append(footer_buf, 16)) return error;
        return write_pipeline_->Flush();
    }
    ssize_t written = axiom::storage::write(wal_fd_, footer_buf, 16);
    if (written != 16) {
        return std::error_code(errno, std::system_category());
    }
    
    return std::error_code();
}

void WAL::EncodeFooter(uint8_t* footer_buf) const {
    for (size_t i = 0; i < 8; ++i) {
        footer_buf[i] = static_cast<uint8_t>((first_sequence_number_ >> (8 * i)) & 0xFF);
        footer_buf[8 + i] = static_cast<uint8_t>((last_sequence_number_ >> (8 * i)) & 0xFF);
    }
}

std::pair<uint64_t, uint64_t> WAL::ReadSequenceNumberRange(const std::string& wal_file_path) {
    if (wal_frame::IsFramed(wal_file_path)) {
        const auto result = wal_frame::Read(wal_file_path, SIZE_MAX - wal_frame::kTrailer);
        return result.frames ? std::make_pair(result.first, result.last) : std::make_pair(uint64_t{0}, uint64_t{0});
    }
    int fd = axiom::storage::open(wal_file_path.c_str(), O_RDONLY);
    if (fd < 0) {
        return {0, 0};
    }
    
    // Check file size first
    off_t file_size = axiom::storage::lseek(fd, 0, SEEK_END);
    if (file_size < 16) {  // Need at least footer (16 bytes)
        // Try to read header only if file is at least 8 bytes
        if (file_size >= 8) {
            uint8_t header_buf[8];
            ssize_t read_bytes = axiom::storage::pread(fd, header_buf, 8, 0);
            axiom::storage::close(fd);
            if (read_bytes == 8) {
                uint64_t first_seq = static_cast<uint64_t>(header_buf[0]) |
                                    (static_cast<uint64_t>(header_buf[1]) << 8) |
                                    (static_cast<uint64_t>(header_buf[2]) << 16) |
                                    (static_cast<uint64_t>(header_buf[3]) << 24) |
                                    (static_cast<uint64_t>(header_buf[4]) << 32) |
                                    (static_cast<uint64_t>(header_buf[5]) << 40) |
                                    (static_cast<uint64_t>(header_buf[6]) << 48) |
                                    (static_cast<uint64_t>(header_buf[7]) << 56);
                return {first_seq, 0};  // No footer yet
            }
        }
        axiom::storage::close(fd);
        return {0, 0};
    }
    
    // Read footer (last 16 bytes) which contains both first and last sequence numbers
    uint8_t footer_buf[16];
    ssize_t read_bytes = axiom::storage::pread(fd, footer_buf, 16, file_size - 16);
    
    if (read_bytes != 16) {
        // Fall back to reading header if footer read failed
        uint8_t header_buf[8];
        read_bytes = axiom::storage::pread(fd, header_buf, 8, 0);
        axiom::storage::close(fd);
        if (read_bytes == 8) {
            uint64_t first_seq = static_cast<uint64_t>(header_buf[0]) |
                                (static_cast<uint64_t>(header_buf[1]) << 8) |
                                (static_cast<uint64_t>(header_buf[2]) << 16) |
                                (static_cast<uint64_t>(header_buf[3]) << 24) |
                                (static_cast<uint64_t>(header_buf[4]) << 32) |
                                (static_cast<uint64_t>(header_buf[5]) << 40) |
                                (static_cast<uint64_t>(header_buf[6]) << 48) |
                                (static_cast<uint64_t>(header_buf[7]) << 56);
            return {first_seq, 0};
        }
        return {0, 0};
    }
    
    axiom::storage::close(fd);
    
    // Parse footer: first 8 bytes = first_seq, last 8 bytes = last_seq
    uint64_t first_seq = static_cast<uint64_t>(footer_buf[0]) |
                        (static_cast<uint64_t>(footer_buf[1]) << 8) |
                        (static_cast<uint64_t>(footer_buf[2]) << 16) |
                        (static_cast<uint64_t>(footer_buf[3]) << 24) |
                        (static_cast<uint64_t>(footer_buf[4]) << 32) |
                        (static_cast<uint64_t>(footer_buf[5]) << 40) |
                        (static_cast<uint64_t>(footer_buf[6]) << 48) |
                        (static_cast<uint64_t>(footer_buf[7]) << 56);
    
    uint64_t last_seq = static_cast<uint64_t>(footer_buf[8]) |
                        (static_cast<uint64_t>(footer_buf[9]) << 8) |
                        (static_cast<uint64_t>(footer_buf[10]) << 16) |
                        (static_cast<uint64_t>(footer_buf[11]) << 24) |
                        (static_cast<uint64_t>(footer_buf[12]) << 32) |
                        (static_cast<uint64_t>(footer_buf[13]) << 40) |
                        (static_cast<uint64_t>(footer_buf[14]) << 48) |
                        (static_cast<uint64_t>(footer_buf[15]) << 56);
    
    return {first_seq, last_seq};
}

std::error_code WAL::CloseWALFile() {
    // No worker may retain a buffer or descriptor after this point. Stop drains
    // every submitted job even when a sticky error suppressed the footer; a
    // shared (handed-off) pipeline must have finished this file's blocks.
    if (write_pipeline_ && wal_fd_ >= 0) RememberError(write_pipeline_->WaitFdIdle(wal_fd_));
    write_pipeline_.reset();
    if (retire_pipeline_ && wal_fd_ >= 0) RememberError(retire_pipeline_->WaitFdIdle(wal_fd_));
    retire_pipeline_.reset();
    spare_pipeline_.reset();
    if (wal_fd_ >= 0) {
        if (axiom::storage::close(wal_fd_) != 0)
            RememberError(std::error_code(errno ? errno : EIO, std::system_category()));
        wal_fd_ = -1;
    }
    // O_DIRECT mode allocates a second fd and an aligned bounce buffer. A NEW WAL
    // object is constructed per rotation (database.cpp:4085/4176/4193), so failing to
    // release these here would leak one fd and one buffer PER ROTATION -- ~28 rotations
    // in a single 20M/60M churn run, and unbounded over a long-lived process.
    if (meta_fd_ >= 0) {
        if (axiom::storage::close(meta_fd_) != 0)
            RememberError(std::error_code(errno ? errno : EIO, std::system_category()));
        meta_fd_ = -1;
    }
    if (dio_buf_ != nullptr) {
        std::free(dio_buf_);
        dio_buf_ = nullptr;
        dio_buf_cap_ = 0;
    }
    dio_tail_.clear();
    dio_pos_ = 0;
    return RememberError({});
}

} // namespace axiom
