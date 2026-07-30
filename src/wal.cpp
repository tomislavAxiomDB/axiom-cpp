#include "wal.h"
#include "io_account.h"
#include "varint.h"
#include <unistd.h>
#include <fcntl.h>
#include <cstring>
#include <algorithm>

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
WAL::WAL(const WALConfig& config)
    : config_(config),
      buffer_(config.num_memtables),
      wal_fd_(-1),
      first_sequence_number_(0),
      last_sequence_number_(0),
      header_written_(false) {
    // Open WAL file
    std::error_code error = OpenWALFile();
    if (error) {
        // TODO: Handle error appropriately
        // For now, we'll fail on first Append if file can't be opened
    }
}

WAL::~WAL() {
    // Flush any remaining buffered writes
    Flush();
    // Write footer with last sequence number before closing
    if (header_written_ && last_sequence_number_ > 0) {
        WriteFooter();
    }
    CloseWALFile();
}

std::error_code WAL::Append(const uint8_t* key, size_t key_len,
                            const uint8_t* value, size_t value_len,
                            uint64_t sequence_number,
                            uint32_t& memtable_index) {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    memtable_index = buffer_.next_memtable_counter.fetch_add(1) % config_.num_memtables;
    // Synchronous callers keep the historical durability behavior: flushes
    // triggered by this path fsync.
    return AppendLocked(key, key_len, value, value_len, sequence_number,
                        /*fsync_on_flush=*/true);
}

std::error_code WAL::AppendRaw(const uint8_t* key, size_t key_len,
                               const uint8_t* value, size_t value_len,
                               uint64_t sequence_number) {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    // Drainer path: size-triggered flushes write() without fsync; the drainer
    // applies the group-fsync interval via FlushRaw(true).
    return AppendLocked(key, key_len, value, value_len, sequence_number,
                        /*fsync_on_flush=*/false);
}

std::unique_lock<std::mutex> WAL::BeginBatch() {
    return std::unique_lock<std::mutex>(buffer_.lock);
}

std::error_code WAL::AppendRawBatched(const uint8_t* key, size_t key_len,
                                      const uint8_t* value, size_t value_len,
                                      uint64_t sequence_number) {
    // buffer_.lock is held by the caller's BeginBatch() guard for the whole run.
    return AppendLocked(key, key_len, value, value_len, sequence_number,
                        /*fsync_on_flush=*/false);
}

std::error_code WAL::FlushRaw(bool fsync_now) {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    return FlushFlatLocked(fsync_now);
}

std::error_code WAL::Flush() {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    return FlushFlatLocked(/*fsync_now=*/true);
}

size_t WAL::GetBufferedEntries() const {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    return buffer_.num_entries;
}

size_t WAL::GetBufferedBytes() const {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    return buffer_.total_bytes;
}

std::error_code WAL::AppendLocked(const uint8_t* key, size_t key_len,
                                  const uint8_t* value, size_t value_len,
                                  uint64_t sequence_number, bool fsync_on_flush) {
    // Header carries the first sequence number; write it lazily on first entry.
    if (!header_written_) {
        std::error_code error = WriteHeader(sequence_number);
        if (error) {
            return error;
        }
        first_sequence_number_ = sequence_number;
        header_written_ = true;
    }

    // Serialize in place (wire format v2, see header comment): explicit 8-byte
    // seq, then varint-framed key and value. No per-entry heap allocation, no
    // per-entry syscalls — the flat buffer flushes with ONE write().
    auto& flat = buffer_.flat;
    uint8_t seq_buf[8];
    for (int i = 0; i < 8; ++i) seq_buf[i] = static_cast<uint8_t>(sequence_number >> (8 * i));
    uint8_t key_len_buf[VARINT_MAX_BYTES];
    size_t key_len_bytes = EncodeVarint(key_len_buf, VARINT_MAX_BYTES, static_cast<uint32_t>(key_len));
    uint8_t val_len_buf[VARINT_MAX_BYTES];
    size_t val_len_bytes = EncodeVarint(val_len_buf, VARINT_MAX_BYTES, static_cast<uint32_t>(value_len));
    if (key_len_bytes == 0 || val_len_bytes == 0) {
        return std::error_code(EINVAL, std::system_category());
    }
    flat.insert(flat.end(), seq_buf, seq_buf + 8);
    flat.insert(flat.end(), key_len_buf, key_len_buf + key_len_bytes);
    flat.insert(flat.end(), key, key + key_len);
    flat.insert(flat.end(), val_len_buf, val_len_buf + val_len_bytes);
    flat.insert(flat.end(), value, value + value_len);

    buffer_.total_bytes = flat.size();
    buffer_.num_entries++;
    // Footer reports the RANGE of sequence numbers: entries may be slightly
    // out of order in the file (decoupled writers), so track the max.
    if (sequence_number > last_sequence_number_) {
        last_sequence_number_ = sequence_number;
    }

    if (buffer_.total_bytes >= config_.max_bytes_threshold ||
        buffer_.num_entries >= config_.max_entries_threshold) {
        return FlushFlatLocked(fsync_on_flush);
    }
    return std::error_code();
}

std::error_code WAL::FlushFlatLocked(bool fsync_now) {
    if (buffer_.flat.empty()) {
        if (fsync_now && wal_fd_ >= 0 && fsync(wal_fd_) != 0) {
            return std::error_code(errno, std::system_category());
        }
        return std::error_code();
    }
    if (wal_fd_ < 0) {
        std::error_code error = OpenWALFile();
        if (error) {
            return error;
        }
    }
    size_t off = 0;
    while (off < buffer_.flat.size()) {
        ssize_t written;
        {
            IoScope io(IoAccount::kWalWrite, buffer_.flat.size() - off);
            written = write(wal_fd_, buffer_.flat.data() + off, buffer_.flat.size() - off);
            io.Settle(written);
        }
        if (written < 0) {
            return std::error_code(errno, std::system_category());
        }
        off += static_cast<size_t>(written);
    }
    if (fsync_now && fsync(wal_fd_) != 0) {
        return std::error_code(errno, std::system_category());
    }
    buffer_.flat.clear();
    buffer_.total_bytes = 0;
    buffer_.num_entries = 0;
    return std::error_code();
}

std::error_code WAL::WriteHeader(uint64_t first_sequence_number) {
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
    
    ssize_t written = write(wal_fd_, seq_buf, 8);
    if (written != 8) {
        return std::error_code(errno, std::system_category());
    }
    
    return std::error_code();
}

size_t WAL::CalculateEntrySize(size_t key_len, size_t value_len) const {
    // Varint encoding overhead: max 5 bytes per varint
    size_t key_len_varint_size = (key_len < 128) ? 1 : ((key_len < 16384) ? 2 : 5);
    size_t val_len_varint_size = (value_len < 128) ? 1 : ((value_len < 16384) ? 2 : 5);
    
    return key_len_varint_size + key_len + val_len_varint_size + value_len;
}

std::error_code WAL::OpenWALFile() {
    if (wal_fd_ >= 0) {
        return std::error_code();  // Already open
    }
    
    // Check if file exists to determine if we need to write header
    // Use O_CREAT | O_EXCL to detect new file, fall back to append if exists
    wal_fd_ = open(config_.wal_file_path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (wal_fd_ < 0) {
        if (errno == EEXIST) {
            // File exists, open in append mode and read header
            wal_fd_ = open(config_.wal_file_path.c_str(), O_RDWR | O_APPEND, 0644);
            if (wal_fd_ < 0) {
                return std::error_code(errno, std::system_category());
            }
            // Read existing header to get first_sequence_number
            uint8_t seq_buf[8];
            ssize_t read_bytes = pread(wal_fd_, seq_buf, 8, 0);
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
    
    return std::error_code();
}

std::pair<uint64_t, uint64_t> WAL::GetSequenceNumberRange() const {
    return {first_sequence_number_, last_sequence_number_};
}

std::error_code WAL::WriteFooter() {
    if (wal_fd_ < 0) {
        return std::error_code(EINVAL, std::system_category());
    }
    
    // Write both first and last sequence numbers as fixed 16-byte little-endian footer
    // Format: [first_seq (8 bytes)] [last_seq (8 bytes)]
    uint8_t footer_buf[16];
    
    // Write first_sequence_number (bytes 0-7)
    footer_buf[0] = static_cast<uint8_t>(first_sequence_number_ & 0xFF);
    footer_buf[1] = static_cast<uint8_t>((first_sequence_number_ >> 8) & 0xFF);
    footer_buf[2] = static_cast<uint8_t>((first_sequence_number_ >> 16) & 0xFF);
    footer_buf[3] = static_cast<uint8_t>((first_sequence_number_ >> 24) & 0xFF);
    footer_buf[4] = static_cast<uint8_t>((first_sequence_number_ >> 32) & 0xFF);
    footer_buf[5] = static_cast<uint8_t>((first_sequence_number_ >> 40) & 0xFF);
    footer_buf[6] = static_cast<uint8_t>((first_sequence_number_ >> 48) & 0xFF);
    footer_buf[7] = static_cast<uint8_t>((first_sequence_number_ >> 56) & 0xFF);
    
    // Write last_sequence_number (bytes 8-15)
    footer_buf[8] = static_cast<uint8_t>(last_sequence_number_ & 0xFF);
    footer_buf[9] = static_cast<uint8_t>((last_sequence_number_ >> 8) & 0xFF);
    footer_buf[10] = static_cast<uint8_t>((last_sequence_number_ >> 16) & 0xFF);
    footer_buf[11] = static_cast<uint8_t>((last_sequence_number_ >> 24) & 0xFF);
    footer_buf[12] = static_cast<uint8_t>((last_sequence_number_ >> 32) & 0xFF);
    footer_buf[13] = static_cast<uint8_t>((last_sequence_number_ >> 40) & 0xFF);
    footer_buf[14] = static_cast<uint8_t>((last_sequence_number_ >> 48) & 0xFF);
    footer_buf[15] = static_cast<uint8_t>((last_sequence_number_ >> 56) & 0xFF);
    
    ssize_t written = write(wal_fd_, footer_buf, 16);
    if (written != 16) {
        return std::error_code(errno, std::system_category());
    }
    
    return std::error_code();
}

std::pair<uint64_t, uint64_t> WAL::ReadSequenceNumberRange(const std::string& wal_file_path) {
    int fd = open(wal_file_path.c_str(), O_RDONLY);
    if (fd < 0) {
        return {0, 0};
    }
    
    // Check file size first
    off_t file_size = lseek(fd, 0, SEEK_END);
    if (file_size < 16) {  // Need at least footer (16 bytes)
        // Try to read header only if file is at least 8 bytes
        if (file_size >= 8) {
            uint8_t header_buf[8];
            ssize_t read_bytes = pread(fd, header_buf, 8, 0);
            close(fd);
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
        close(fd);
        return {0, 0};
    }
    
    // Read footer (last 16 bytes) which contains both first and last sequence numbers
    uint8_t footer_buf[16];
    ssize_t read_bytes = pread(fd, footer_buf, 16, file_size - 16);
    
    if (read_bytes != 16) {
        // Fall back to reading header if footer read failed
        uint8_t header_buf[8];
        read_bytes = pread(fd, header_buf, 8, 0);
        close(fd);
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
    
    close(fd);
    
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

void WAL::CloseWALFile() {
    if (wal_fd_ >= 0) {
        close(wal_fd_);
        wal_fd_ = -1;
    }
}

} // namespace axiom

