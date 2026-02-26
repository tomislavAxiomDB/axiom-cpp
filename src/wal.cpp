#include "wal.h"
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
    // Reserve space to avoid frequent reallocations
    keys.reserve(1000);
    values.reserve(1000);
    sequence_numbers.reserve(1000);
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
    // Calculate entry size
    size_t entry_size = CalculateEntrySize(key_len, value_len);
    
    // Acquire lock (first thread becomes leader, others join batch)
    std::lock_guard<std::mutex> lock(buffer_.lock);
    
    // Handle large entries that exceed threshold
    if (entry_size >= config_.max_bytes_threshold) {
        // Flush current buffer if it has entries
        if (buffer_.num_entries > 0) {
            std::error_code error = FlushBuffer();
            if (error) {
                return error;
            }
        }
        
        // Write header if this is the first entry
        if (!header_written_) {
            std::error_code error = WriteHeader(sequence_number);
            if (error) {
                return error;
            }
            first_sequence_number_ = sequence_number;
            header_written_ = true;
        }
        
        // Write large entry immediately (can't be batched)
        std::error_code error = WriteEntry(key, key_len, value, value_len);
        if (error) {
            return error;
        }
        
        // Update last sequence number
        last_sequence_number_ = sequence_number;
        
        // Select memtable index (round-robin)
        memtable_index = buffer_.next_memtable_counter.fetch_add(1) % config_.num_memtables;
        
        return std::error_code();
    }
    
    // Write header if this is the first entry
    if (!header_written_) {
        std::error_code error = WriteHeader(sequence_number);
        if (error) {
            return error;
        }
        first_sequence_number_ = sequence_number;
        header_written_ = true;
    }
    
    // Add to buffer (copying data)
    buffer_.keys.push_back(std::vector<uint8_t>(key, key + key_len));
    buffer_.values.push_back(std::vector<uint8_t>(value, value + value_len));
    buffer_.sequence_numbers.push_back(sequence_number);  // Track for last_seq update
    buffer_.total_bytes += entry_size;
    buffer_.num_entries++;
    
    // Select memtable index (round-robin)
    memtable_index = buffer_.next_memtable_counter.fetch_add(1) % config_.num_memtables;
    
    // Check if we should flush
    bool should_flush = (buffer_.total_bytes >= config_.max_bytes_threshold) ||
                        (buffer_.num_entries >= config_.max_entries_threshold);
    
    if (should_flush) {
        // Flush buffer (lock is still held, but I/O happens here)
        std::error_code error = FlushBuffer();
        if (error) {
            return error;
        }
    }
    
    // Lock is released here (RAII)
    return std::error_code();
}

std::error_code WAL::Flush() {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    return FlushBuffer();
}

size_t WAL::GetBufferedEntries() const {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    return buffer_.num_entries;
}

size_t WAL::GetBufferedBytes() const {
    std::lock_guard<std::mutex> lock(buffer_.lock);
    return buffer_.total_bytes;
}

std::error_code WAL::FlushBuffer() {
    if (buffer_.num_entries == 0) {
        return std::error_code();
    }
    
    // Ensure WAL file is open
    if (wal_fd_ < 0) {
        std::error_code error = OpenWALFile();
        if (error) {
            return error;
        }
    }
    
    // Serialize all entries in the buffer
    // Format: [varint key_len][key][varint val_len][value]... for each entry
    // (Sequence numbers are in header, not per entry)
    for (size_t i = 0; i < buffer_.num_entries; ++i) {
        std::error_code error = WriteEntry(
            buffer_.keys[i].data(),
            buffer_.keys[i].size(),
            buffer_.values[i].data(),
            buffer_.values[i].size()
        );
        if (error) {
            return error;
        }
    }
    
    // Update last sequence number from the last entry in buffer
    if (buffer_.num_entries > 0) {
        last_sequence_number_ = buffer_.sequence_numbers[buffer_.num_entries - 1];
    }
    
    // Sync to disk (single fsync for entire batch)
    if (fsync(wal_fd_) != 0) {
        return std::error_code(errno, std::system_category());
    }
    
    // Clear buffer
    buffer_.keys.clear();
    buffer_.values.clear();
    buffer_.sequence_numbers.clear();
    buffer_.total_bytes = 0;
    buffer_.num_entries = 0;
    
    return std::error_code();
}

std::error_code WAL::WriteEntry(const uint8_t* key, size_t key_len,
                                const uint8_t* value, size_t value_len) {
    // Encode key length as varint
    uint8_t key_len_buf[VARINT_MAX_BYTES];
    size_t key_len_bytes = EncodeVarint(key_len_buf, VARINT_MAX_BYTES, static_cast<uint32_t>(key_len));
    if (key_len_bytes == 0) {
        return std::error_code(EINVAL, std::system_category());
    }
    
    // Encode value length as varint
    uint8_t val_len_buf[VARINT_MAX_BYTES];
    size_t val_len_bytes = EncodeVarint(val_len_buf, VARINT_MAX_BYTES, static_cast<uint32_t>(value_len));
    if (val_len_bytes == 0) {
        return std::error_code(EINVAL, std::system_category());
    }
    
    // Write key length
    ssize_t written = write(wal_fd_, key_len_buf, key_len_bytes);
    if (written != static_cast<ssize_t>(key_len_bytes)) {
        return std::error_code(errno, std::system_category());
    }
    
    // Write key
    written = write(wal_fd_, key, key_len);
    if (written != static_cast<ssize_t>(key_len)) {
        return std::error_code(errno, std::system_category());
    }
    
    // Write value length
    written = write(wal_fd_, val_len_buf, val_len_bytes);
    if (written != static_cast<ssize_t>(val_len_bytes)) {
        return std::error_code(errno, std::system_category());
    }
    
    // Write value
    written = write(wal_fd_, value, value_len);
    if (written != static_cast<ssize_t>(value_len)) {
        return std::error_code(errno, std::system_category());
    }
    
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

