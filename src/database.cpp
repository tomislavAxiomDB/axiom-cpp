#include "database.h"
#include "varint.h"
#include <zstd.h>
#include <filesystem>
#include <system_error>
#include <thread>
#include <chrono>
#include <iostream>
#include <iomanip>
#include <fstream>
#include <algorithm>
#include <set>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <atomic>

namespace axiom {

Database::Database(const DatabaseConfig& config)
    : config_(config),
      active_memtable_set_(nullptr),
      shutdown_flag_(false),
      in_flight_flushes_(0),
      next_bucket_id_(0),
      next_sequence_number_(0),
      next_wal_id_(0),
      trl_map_(std::make_unique<TRLMap>(1ULL << 24, 8, 8)) {  // bitSpaceSize 2^24, lookahead 8, value 8
    // Create data directory if it doesn't exist
    std::error_code ec;
    std::filesystem::create_directories(config_.data_directory, ec);
    
    // Load WAL metadata from existing WAL files
    LoadWALMetadata();
    
    // Load bucket metadata from existing bucket files
    LoadBucketMetadata();
    
    // Load bucket creation timestamps
    LoadBucketTimestamps();
    
    // Print bucket statistics
    PrintBucketStats();
    
    // Ensure active memtable set exists (this will also create the first WAL)
    EnsureActiveMemtableSet();
    
    // Start background flush threads
    flush_threads_.reserve(config_.num_flush_threads);
    for (size_t i = 0; i < config_.num_flush_threads; ++i) {
        flush_threads_.emplace_back(&Database::FlushWorkerThread, this);
    }
}

Database::~Database() {
    Shutdown();
}

std::error_code Database::Put(const uint8_t* key, size_t key_len,
                              const uint8_t* value, size_t value_len) {
    // Copy key and value data immediately to ensure lifetime for both WAL and memtable
    std::vector<uint8_t> key_copy(key, key + key_len);
    std::vector<uint8_t> value_copy(value, value + value_len);
    
    // Generate global sequence number (before WAL and memtable operations)
    uint64_t sequence_number = next_sequence_number_.fetch_add(1, std::memory_order_relaxed);
    
    // Phase 1: WAL Append
    uint32_t memtable_index = 0;
    std::error_code error;
    {
        std::lock_guard<std::mutex> lock(wal_mutex_);
        if (!wal_) {
            CreateNewWAL();
        }
        error = wal_->Append(key_copy.data(), key_copy.size(), value_copy.data(), value_copy.size(), sequence_number, memtable_index);
    }
    if (error) {
        return error;
    }
    
    // Phase 2: Memtable Insertion
    // Ensure active memtable set exists
    EnsureActiveMemtableSet();
    
    // Select memtable atomically, swapping set if needed
    Memtable* memtable = nullptr;
    {
        std::lock_guard<std::mutex> lock(active_set_mutex_);
        
        // Ensure we have an active set
        if (!active_memtable_set_) {
            active_memtable_set_ = new MemtableSet(
                config_.num_memtables,
                config_.max_memtable_size
            );
        }
        
        // Try to select memtable using index from WAL phase
        if (!active_memtable_set_->IsLocked()) {
            // Try to get the memtable at the specified index first
            auto memtables = active_memtable_set_->GetMemtables();
            if (memtable_index < memtables.size() && !memtables[memtable_index]->IsFull()) {
                memtable = memtables[memtable_index];
            } else {
                // Fall back to round-robin selection
                memtable = active_memtable_set_->SelectMemtable();
            }
        }
        
        // If selection failed (all full or locked), atomically swap and select from new set
        if (!memtable) {
            // Lock the old set to prevent new writes
            active_memtable_set_->Lock();
            
            // Capture the WAL file path for this memtable set before creating a new one
            std::string wal_file_path;
            {
                std::lock_guard<std::mutex> wal_lock(wal_mutex_);
                wal_file_path = current_wal_file_path_;
            }
            
            // Move to flush queue with its WAL file path
            {
                std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
                flush_queue_.push({active_memtable_set_, wal_file_path});
                active_memtable_set_ = nullptr;  // Transfer ownership to queue
            }
            
            // Create new active MemtableSet
            active_memtable_set_ = new MemtableSet(
                config_.num_memtables,
                config_.max_memtable_size
            );
            // Create a new WAL for the new memtable set
            CreateNewWAL();
            
            // Select from new set (should always succeed since it's empty)
            memtable = active_memtable_set_->SelectMemtable();
        }
    }
    
    // Update memtable (memtable operations are thread-safe)
    memtable->Put(key_copy.data(), key_copy.size(), value_copy.data(), value_copy.size(), sequence_number);
    
    return std::error_code{};
}

// // Helper function to read a page that might be needed for spanning entries
// static bool ReadPage(const std::string& sstable_path, size_t page_offset, 
//                      void** aligned_buffer_out, uint8_t** page_buffer_out, ssize_t* bytes_read_out) {
//     int fd = open(sstable_path.c_str(), O_RDONLY | O_DIRECT);
//     if (fd < 0) {
//         return false;
//     }
    
//     off_t seek_offset = static_cast<off_t>(page_offset * 4096);
//     if (lseek(fd, seek_offset, SEEK_SET) < 0) {
//         close(fd);
//         return false;
//     }
    
//     void* aligned_buffer_raw = nullptr;
//     if (posix_memalign(&aligned_buffer_raw, 4096, 4096) != 0) {
//         close(fd);
//         return false;
//     }
    
//     ssize_t bytes_read = read(fd, aligned_buffer_raw, 4096);
//     close(fd);
    
//     if (bytes_read < 0) {
//         free(aligned_buffer_raw);
//         return false;
//     }
    
//     *aligned_buffer_out = aligned_buffer_raw;
//     *page_buffer_out = static_cast<uint8_t*>(aligned_buffer_raw);
//     *bytes_read_out = bytes_read;
//     return true;
// }

// bool Database::Get(const uint8_t* key, size_t key_len,
//                    std::vector<uint8_t>& value_out,
//                    std::error_code& error) {
//     error = std::error_code{};
//     std::vector<uint8_t> key_vec(key, key + key_len);
    
//     static std::atomic<int> get_call_count(0);
//     static std::atomic<int> memtable_checks(0);
//     static std::atomic<int> bucket_iterations(0);
//     static std::atomic<int> candidate_pages_found(0);
//     static std::atomic<int> files_opened(0);
//     static std::atomic<int> files_failed(0);
//     static std::atomic<int> pages_read(0);
//     static std::atomic<int> pages_searched(0);
    
//     int call_num = get_call_count.fetch_add(1) + 1;
//     bool debug = (call_num <= 10);  // Debug first 10 calls
    
//     if (debug) {
//         std::cout << "[Get #" << call_num << "] Key length: " << key_len << std::endl;
//     }
    
//     // First, check memtables (newest first)
//     {
//         std::lock_guard<std::mutex> lock(active_set_mutex_);
//         if (active_memtable_set_) {
//             auto memtables = active_memtable_set_->GetMemtables();
//             memtable_checks.fetch_add(memtables.size());
//             if (debug) {
//                 std::cout << "[Get #" << call_num << "] Checking " << memtables.size() << " memtables" << std::endl;
//             }
//             // Iterate in reverse order (newest memtable first)
//             for (auto it = memtables.rbegin(); it != memtables.rend(); ++it) {
//                 Memtable* memtable = *it;
//                 if (memtable->Get(key, key_len, value_out)) {
//                     if (debug) {
//                         std::cout << "[Get #" << call_num << "] Found in memtable!" << std::endl;
//                     }
//                     return true;
//                 }
//             }
//         } else {
//             if (debug) {
//                 std::cout << "[Get #" << call_num << "] No active memtable set" << std::endl;
//             }
//         }
//     }
    
//     // If not found in memtables, check SSTables (buckets)
//     // Iterate buckets from most recent to least recent
//     {
//         std::lock_guard<std::mutex> timestamps_lock(bucket_timestamps_mutex_);
//         std::lock_guard<std::mutex> metadata_lock(bucket_metadata_mutex_);
        
//         if (debug) {
//             std::cout << "[Get #" << call_num << "] Entering bucket iteration. Total buckets: " 
//                       << buckets_by_timestamp_.size() << std::endl;
//         }
        
//         int buckets_checked = 0;
//         for (auto it = buckets_by_timestamp_.rbegin(); it != buckets_by_timestamp_.rend(); ++it) {
//             buckets_checked++;
//             bucket_iterations.fetch_add(1);
//             const std::string& bucket_id = it->second;
//             bool should_exit_bucket = false;  // Flag to exit bucket when mismatch occurs after crossing page boundary
            
//             if (debug) {
//                 std::cout << "[Get #" << call_num << "] Checking bucket: " << bucket_id << std::endl;
//             }
            
//             // Check if bucket has metadata loaded
//             auto metadata_it = bucket_metadata_.find(bucket_id);
//             if (metadata_it == bucket_metadata_.end()) {
//                 if (debug) {
//                     std::cout << "[Get #" << call_num << "] Bucket " << bucket_id << " has no metadata" << std::endl;
//                 }
//                 continue;
//             }
            
//             const BucketMetadata& metadata = metadata_it->second;
            
//             // Find candidate pages for this key
//             size_t candidate_page = metadata.find_candidate_page(key_vec);
//             if (candidate_page == SIZE_MAX) {
//                 continue;  // Key not found in this bucket
//             }
//             candidate_pages_found.fetch_add(candidate_pages.size());
            
//             if (debug) {
//                 std::cout << "[Get #" << call_num << "] Found " << candidate_pages.size() << " candidate pages in bucket " << bucket_id << std::endl;
//             }
            
//             // Search each candidate page
//             for (size_t page_index : candidate_pages) {
//                 pages_searched.fetch_add(1);
//                 // Get SSTable path and page offset
//                 std::string sstable_path = metadata.get_sstable_path(page_index, config_.data_directory);
//                 size_t page_offset_in_sstable = metadata.get_page_offset_in_sstable(page_index);
                
//                 if (debug) {
//                     std::cout << "[Get #" << call_num << "] Opening file: " << sstable_path 
//                               << " at page offset: " << page_offset_in_sstable << std::endl;
//                 }
                
//                 // Read the page (4096 bytes) with O_DIRECT for real disk I/O
//                 int fd = open(sstable_path.c_str(), O_RDONLY | O_DIRECT);
//                 if (fd < 0) {
//                     files_failed.fetch_add(1);
//                     if (debug) {
//                         std::cerr << "[Get #" << call_num << "] Failed to open file: " << sstable_path 
//                                   << " (errno: " << errno << ")" << std::endl;
//                     }
//                     // File doesn't exist or can't be opened, skip this page
//                     continue;
//                 }
//                 files_opened.fetch_add(1);
                
//                 // Seek to the page
//                 off_t seek_offset = static_cast<off_t>(page_offset_in_sstable * 4096);
//                 if (lseek(fd, seek_offset, SEEK_SET) < 0) {
//                     close(fd);
//                     continue;
//                 }
                
//                 // Allocate aligned buffer for O_DIRECT (requires 4096-byte alignment)
//                 void* aligned_buffer_raw = nullptr;
//                 if (posix_memalign(&aligned_buffer_raw, 4096, 4096) != 0) {
//                     close(fd);
//                     continue;
//                 }
//                 uint8_t* page_buffer = static_cast<uint8_t*>(aligned_buffer_raw);
//                 bool buffer_freed = false;  // Track if buffer was freed early
                
//                 // Read the page
//                 ssize_t bytes_read = read(fd, page_buffer, 4096);
//                 close(fd);
                
//                 if (bytes_read < 2) {
//                     // Page too small or read error
//                     free(aligned_buffer_raw);
//                     continue;
//                 }
                
//                 // Parse page header: first 2 bytes are offset to first key-value pair
//                 size_t data_offset = (static_cast<size_t>(page_buffer[0]) << 8) | page_buffer[1];
                
//                 if (data_offset >= 4096) {
//                     // Invalid offset
//                     free(aligned_buffer_raw);
//                     continue;
//                 }
                
//                 // Search through key-value pairs in the page
//                 size_t pos = data_offset;
//                 while (pos < static_cast<size_t>(bytes_read)) {
//                     // Decode key length
//                     if (pos + VARINT_MAX_BYTES > static_cast<size_t>(bytes_read)) {
//                         break;  // Not enough bytes for varint
//                     }
                    
//                     auto [key_len_decoded, key_len_bytes] = DecodeVarint(page_buffer + pos, bytes_read - pos);
//                     if (key_len_bytes == 0) {
//                         break;  // Invalid varint
//                     }
                    
//                     pos += key_len_bytes;
                    
//                     // Incremental key reading with early exit
//                     size_t key_start_pos = pos;
//                     size_t key_end_pos = pos + key_len_decoded;
//                     bool key_spans = key_end_pos > static_cast<size_t>(bytes_read);
                    
//                     // Track key reading state
//                     size_t key_bytes_read = 0;
//                     size_t key_bytes_remaining = key_len_decoded;
//                     bool key_matched = true;
//                     bool crossed_page_boundary = false;
                    
//                     // Read and compare key incrementally
//                     size_t current_page_idx = page_index;
//                     uint8_t* current_page_buf = page_buffer;
//                     void* current_page_aligned = aligned_buffer_raw;  // Track for cleanup
//                     bool current_page_owned = false;  // First page is already allocated
                    
//                     // Read first chunk from current page
//                     size_t bytes_available_in_current = (key_end_pos <= static_cast<size_t>(bytes_read)) 
//                         ? key_len_decoded 
//                         : (bytes_read - key_start_pos);
                    
//                     if (bytes_available_in_current > 0) {
//                         // Compare first chunk
//                         size_t compare_len = std::min(bytes_available_in_current, key_len);
//                         int cmp_result = std::memcmp(current_page_buf + key_start_pos, key, compare_len);
                        
//                         if (cmp_result != 0) {
//                             // Mismatch in first page - key doesn't match
//                             key_matched = false;
//                         } else {
//                             // Chunks match so far, check if we can determine a mismatch
//                             // If we've compared the full lookup key but stored key is longer, it's a mismatch
//                             if (compare_len >= key_len && key_len < key_len_decoded) {
//                                 key_matched = false;
//                             }
//                             // If we've compared the full stored key but lookup key is longer, it's a mismatch
//                             else if (compare_len >= key_len_decoded && key_len > key_len_decoded) {
//                                 key_matched = false;
//                             }
//                             // If keys are same length and we've compared all bytes, they match
//                             // (key_matched is already true, so no need to set it)
//                         }
                        
//                         key_bytes_read += bytes_available_in_current;
//                         key_bytes_remaining -= bytes_available_in_current;
//                     }
                    
//                     // If key spans pages and we haven't found a mismatch yet, continue reading
//                     if (key_spans && key_matched && key_bytes_remaining > 0) {
//                         crossed_page_boundary = true;
                        
//                         // Read remaining key bytes from subsequent pages
//                         size_t next_page_idx = current_page_idx + 1;
//                         size_t key_offset_in_lookup = key_bytes_read;
                        
//                         while (key_bytes_remaining > 0 && key_matched) {
//                             // Check if next page is valid
//                             if (next_page_idx >= metadata.num_pages() || !metadata.is_page_valid(next_page_idx)) {
//                                 key_matched = false;
//                                 break;
//                             }
                            
//                             // Read next page
//                             std::string next_sstable_path = metadata.get_sstable_path(next_page_idx, config_.data_directory);
//                             size_t next_page_offset = metadata.get_page_offset_in_sstable(next_page_idx);
                            
//                             void* next_aligned_buffer_raw = nullptr;
//                             uint8_t* next_page_buffer = nullptr;
//                             ssize_t next_bytes_read = 0;
                            
//                             if (!ReadPage(next_sstable_path, next_page_offset, &next_aligned_buffer_raw, &next_page_buffer, &next_bytes_read)) {
//                                 key_matched = false;
//                                 // next_aligned_buffer_raw is nullptr if ReadPage fails, so no need to free
//                                 break;
//                             }
                            
//                             // Free previous page if we allocated it (not the first page)
//                             if (current_page_owned && current_page_aligned != aligned_buffer_raw) {
//                                 free(current_page_aligned);
//                             }
                            
//                             // Update current page pointers
//                             current_page_idx = next_page_idx;
//                             current_page_buf = next_page_buffer;
//                             current_page_aligned = next_aligned_buffer_raw;
//                             current_page_owned = true;
                            
//                             // Read as much as we can from this page
//                             size_t bytes_to_read = std::min(static_cast<size_t>(next_bytes_read), key_bytes_remaining);
//                             size_t bytes_to_compare = std::min(bytes_to_read, key_len - key_offset_in_lookup);
                            
//                             if (bytes_to_compare > 0) {
//                                 // Compare this chunk
//                                 int cmp_result = std::memcmp(next_page_buffer, key + key_offset_in_lookup, bytes_to_compare);
//                                 if (cmp_result != 0) {
//                                     key_matched = false;
//                                     // Mismatch after crossing page boundary - exit bucket
//                                     free(next_aligned_buffer_raw);
//                                     free(aligned_buffer_raw);
//                                     buffer_freed = true;
//                                     should_exit_bucket = true;
//                                     break;
//                                 }
//                             }
                            
//                             // Check if we've completed comparison and keys have different lengths
//                             // If we've compared the full lookup key but stored key is longer, mismatch
//                             if (key_offset_in_lookup + bytes_to_compare >= key_len && key_len < key_len_decoded) {
//                                 key_matched = false;
//                                 free(next_aligned_buffer_raw);
//                                 free(aligned_buffer_raw);
//                                 buffer_freed = true;
//                                 should_exit_bucket = true;
//                                 break;
//                             }
//                             // If we've read the full stored key but lookup key is longer, mismatch
//                             if (key_bytes_read + bytes_to_read >= key_len_decoded && key_len > key_len_decoded) {
//                                 key_matched = false;
//                                 free(next_aligned_buffer_raw);
//                                 free(aligned_buffer_raw);
//                                 buffer_freed = true;
//                                 should_exit_bucket = true;
//                                 break;
//                             }
                            
//                             key_bytes_read += bytes_to_read;
//                             key_bytes_remaining -= bytes_to_read;
//                             key_offset_in_lookup += bytes_to_read;
                            
//                             // Move to next page if needed
//                             if (key_bytes_remaining > 0) {
//                                 next_page_idx++;
//                             }
//                         }
//                     }
                    
//                     // If we need to exit bucket (mismatch after crossing page boundary), break out of page loop
//                     if (should_exit_bucket) {
//                         break;
//                     }
                    
//                     // Clean up any pages we allocated (except first page)
//                     if (current_page_owned && current_page_aligned != aligned_buffer_raw) {
//                         free(current_page_aligned);
//                     }
                    
//                     // Check if we have a full match
//                     bool full_match = key_matched && key_bytes_read == key_len_decoded && key_len_decoded == key_len;
                    
//                     if (full_match) {
//                         // Keys match! Read the value
//                         // Calculate where value starts (accounting for page span)
//                         size_t value_start_offset = key_end_pos;
//                         size_t value_start_pos_in_page = value_start_offset;
                        
//                         // Determine which page(s) contain the value
//                         bool value_starts_in_current = value_start_pos_in_page < static_cast<size_t>(bytes_read);
//                         bool need_next_page_for_value = !value_starts_in_current || key_spans;
                        
//                         // Read value length varint (might be in current or next page)
//                         size_t value_varint_pos = value_start_pos_in_page;
//                         uint8_t value_len_decoded = 0;
//                         size_t value_len_bytes = 0;
                        
//                         if (value_starts_in_current && value_varint_pos + VARINT_MAX_BYTES <= static_cast<size_t>(bytes_read)) {
//                             // Value varint is in current page
//                             auto result = DecodeVarint(page_buffer + value_varint_pos, bytes_read - value_varint_pos);
//                             value_len_decoded = result.first;
//                             value_len_bytes = result.second;
//                         } else if (need_next_page_for_value) {
//                             // Value varint might be in next page - read next page
//                             size_t next_page_index = page_index + 1;
//                             if (next_page_index >= metadata.num_pages() || !metadata.is_page_valid(next_page_index)) {
//                                 break;
//                             }
                            
//                             std::string next_sstable_path = metadata.get_sstable_path(next_page_index, config_.data_directory);
//                             size_t next_page_offset = metadata.get_page_offset_in_sstable(next_page_index);
//                             int next_fd = open(next_sstable_path.c_str(), O_RDONLY | O_DIRECT);
//                             if (next_fd < 0) {
//                                 break;
//                             }
                            
//                             off_t next_seek_offset = static_cast<off_t>(next_page_offset * 4096);
//                             if (lseek(next_fd, next_seek_offset, SEEK_SET) < 0) {
//                                 close(next_fd);
//                                 break;
//                             }
                            
//                             void* next_aligned_buffer_raw = nullptr;
//                             if (posix_memalign(&next_aligned_buffer_raw, 4096, 4096) != 0) {
//                                 close(next_fd);
//                                 break;
//                             }
//                             uint8_t* next_page_buffer = static_cast<uint8_t*>(next_aligned_buffer_raw);
                            
//                             ssize_t next_bytes_read = read(next_fd, next_page_buffer, 4096);
//                             close(next_fd);
                            
//                             if (next_bytes_read < 0) {
//                                 free(next_aligned_buffer_raw);
//                                 break;
//                             }
                            
//                             // Value varint might start in current page or next page
//                             if (value_starts_in_current) {
//                                 // Combine varint from both pages if needed
//                                 size_t varint_bytes_in_current = bytes_read - value_varint_pos;
//                                 std::vector<uint8_t> varint_buf(VARINT_MAX_BYTES);
//                                 std::memcpy(varint_buf.data(), page_buffer + value_varint_pos, varint_bytes_in_current);
//                                 if (varint_bytes_in_current < VARINT_MAX_BYTES) {
//                                     std::memcpy(varint_buf.data() + varint_bytes_in_current, next_page_buffer, VARINT_MAX_BYTES - varint_bytes_in_current);
//                                 }
//                                 auto result = DecodeVarint(varint_buf.data(), VARINT_MAX_BYTES);
//                                 value_len_decoded = result.first;
//                                 value_len_bytes = result.second;
//                             } else {
//                                 // Value varint is entirely in next page
//                                 size_t varint_pos_in_next = value_varint_pos - bytes_read;
//                                 auto result = DecodeVarint(next_page_buffer + varint_pos_in_next, next_bytes_read - varint_pos_in_next);
//                                 value_len_decoded = result.first;
//                                 value_len_bytes = result.second;
//                             }
                            
//                             if (value_len_bytes == 0) {
//                                 free(next_aligned_buffer_raw);
//                                 break;
//                             }
                            
//                             // Read the full value (might span pages)
//                             size_t value_data_start = value_varint_pos + value_len_bytes;
//                             size_t value_data_start_in_current = (value_data_start < static_cast<size_t>(bytes_read)) ? value_data_start : bytes_read;
//                             size_t value_data_start_in_next = (value_data_start >= static_cast<size_t>(bytes_read)) ? (value_data_start - bytes_read) : 0;
                            
//                             size_t value_bytes_in_current = (value_data_start < static_cast<size_t>(bytes_read)) 
//                                 ? (bytes_read - value_data_start) : 0;
//                             size_t value_bytes_in_next = value_len_decoded - value_bytes_in_current;
                            
//                             if (value_bytes_in_next > static_cast<size_t>(next_bytes_read)) {
//                                 free(next_aligned_buffer_raw);
//                                 break;
//                             }
                            
//                             value_out.resize(value_len_decoded);
//                             if (value_bytes_in_current > 0) {
//                                 std::memcpy(value_out.data(), page_buffer + value_data_start_in_current, value_bytes_in_current);
//                             }
//                             if (value_bytes_in_next > 0) {
//                                 std::memcpy(value_out.data() + value_bytes_in_current, next_page_buffer + value_data_start_in_next, value_bytes_in_next);
//                             }
                            
//                             free(next_aligned_buffer_raw);
                            
//                             if (debug) {
//                                 std::cout << "[Get #" << call_num << "] KEY FOUND! Value length: " << value_len_decoded << std::endl;
//                             }
//                             free(aligned_buffer_raw);
//                             return true;
//                         } else {
//                             // Value varint is in current page - simple case
//                             auto result = DecodeVarint(page_buffer + value_varint_pos, bytes_read - value_varint_pos);
//                             value_len_decoded = result.first;
//                             value_len_bytes = result.second;
                            
//                             if (value_len_bytes == 0) {
//                                 break;
//                             }
                            
//                             size_t value_data_start = value_varint_pos + value_len_bytes;
                            
//                             if (value_data_start + value_len_decoded > static_cast<size_t>(bytes_read)) {
//                                 // Value spans to next page
//                                 size_t next_page_index = page_index + 1;
//                                 if (next_page_index >= metadata.num_pages() || !metadata.is_page_valid(next_page_index)) {
//                                     break;
//                                 }
                                
//                                 std::string next_sstable_path = metadata.get_sstable_path(next_page_index, config_.data_directory);
//                                 size_t next_page_offset = metadata.get_page_offset_in_sstable(next_page_index);
                                
//                                 void* next_aligned_buffer_raw = nullptr;
//                                 uint8_t* next_page_buffer = nullptr;
//                                 ssize_t next_bytes_read = 0;
                                
//                                 if (!ReadPage(next_sstable_path, next_page_offset, &next_aligned_buffer_raw, &next_page_buffer, &next_bytes_read)) {
//                                     break;
//                                 }
                                
//                                 size_t value_bytes_in_current = bytes_read - value_data_start;
//                                 size_t value_bytes_in_next = value_len_decoded - value_bytes_in_current;
                                
//                                 if (value_bytes_in_next > static_cast<size_t>(next_bytes_read)) {
//                                     free(next_aligned_buffer_raw);
//                                     break;
//                                 }
                                
//                                 value_out.resize(value_len_decoded);
//                                 std::memcpy(value_out.data(), page_buffer + value_data_start, value_bytes_in_current);
//                                 std::memcpy(value_out.data() + value_bytes_in_current, next_page_buffer, value_bytes_in_next);
                                
//                                 free(next_aligned_buffer_raw);
                                
//                                 if (debug) {
//                                     std::cout << "[Get #" << call_num << "] KEY FOUND! Value length: " << value_len_decoded << std::endl;
//                                 }
//                                 free(aligned_buffer_raw);
//                                 return true;
//                             }
                            
//                             // Value fits entirely in current page
//                             value_out.assign(page_buffer + value_data_start, page_buffer + value_data_start + value_len_decoded);
//                             if (debug) {
//                                 std::cout << "[Get #" << call_num << "] KEY FOUND! Value length: " << value_len_decoded << std::endl;
//                             }
//                             free(aligned_buffer_raw);
//                             return true;
//                         }
//                     }
                    
//                     // If key didn't match, handle accordingly
//                     if (!full_match) {
//                         // If we crossed page boundary and there was a mismatch, we already exited bucket
//                         // Otherwise, if key fits in first page and doesn't match, continue to next key
//                         if (!crossed_page_boundary) {
//                             // Key fits entirely in first page and doesn't match
//                             // Check if current key is greater than search key (we've passed it)
//                             size_t compare_len = std::min(static_cast<size_t>(key_len_decoded), key_len);
//                             int cmp_result = std::memcmp(page_buffer + key_start_pos, key, compare_len);
                            
//                             if (cmp_result > 0 || (cmp_result == 0 && key_len_decoded > key_len)) {
//                                 // Current key is greater than search key, stop searching this page
//                                 break;
//                             }
                            
//                             // Key is less than search key, skip to next entry
//                         } else {
//                             // We already exited bucket in the incremental reading loop above
//                             // This should not be reached, but handle it just in case
//                             break;
//                         }
//                     } else {
//                         // Key matched! Value reading is handled above in the full_match block
//                         // Continue to skip value reading logic below
//                         continue;
//                     }
                    
//                     // Key doesn't match and is less than search key, skip to next entry
//                     // Need to skip the full entry including value, handling page spans
//                     size_t entry_end = key_end_pos;
                    
//                     // Decode value length to know full entry size
//                     size_t value_varint_pos = entry_end;
//                     if (value_varint_pos + VARINT_MAX_BYTES > static_cast<size_t>(bytes_read)) {
//                         // Value varint spans - need to read next page
//                         size_t next_page_index = page_index + 1;
//                         if (next_page_index >= metadata.num_pages() || !metadata.is_page_valid(next_page_index)) {
//                             break;
//                         }
                        
//                         std::string next_sstable_path = metadata.get_sstable_path(next_page_index, config_.data_directory);
//                         size_t next_page_offset = metadata.get_page_offset_in_sstable(next_page_index);
                        
//                         void* next_aligned_buffer_raw = nullptr;
//                         uint8_t* next_page_buffer = nullptr;
//                         ssize_t next_bytes_read = 0;
                        
//                         if (!ReadPage(next_sstable_path, next_page_offset, &next_aligned_buffer_raw, &next_page_buffer, &next_bytes_read)) {
//                             break;
//                         }
                        
//                         // Combine varint from both pages
//                         std::vector<uint8_t> varint_buf(VARINT_MAX_BYTES);
//                         if (value_varint_pos < static_cast<size_t>(bytes_read)) {
//                             // Varint starts in current page
//                             size_t varint_bytes_in_current = bytes_read - value_varint_pos;
//                             std::memcpy(varint_buf.data(), page_buffer + value_varint_pos, varint_bytes_in_current);
//                             if (varint_bytes_in_current < VARINT_MAX_BYTES) {
//                                 std::memcpy(varint_buf.data() + varint_bytes_in_current, next_page_buffer, VARINT_MAX_BYTES - varint_bytes_in_current);
//                             }
//                         } else {
//                             // Varint is entirely in next page
//                             size_t varint_pos_in_next = value_varint_pos - bytes_read;
//                             if (varint_pos_in_next < static_cast<size_t>(next_bytes_read)) {
//                                 size_t varint_bytes_available = std::min(static_cast<size_t>(VARINT_MAX_BYTES), static_cast<size_t>(next_bytes_read) - varint_pos_in_next);
//                                 std::memcpy(varint_buf.data(), next_page_buffer + varint_pos_in_next, varint_bytes_available);
//                             }
//                         }
//                         auto result = DecodeVarint(varint_buf.data(), VARINT_MAX_BYTES);
//                         uint32_t skip_value_len = result.first;
//                         size_t skip_value_len_bytes = result.second;
                        
//                         free(next_aligned_buffer_raw);
                        
//                         if (skip_value_len_bytes == 0) {
//                             break;
//                         }
                        
//                         // Skip to after this entry (which spans pages)
//                         pos = bytes_read + (value_varint_pos + skip_value_len_bytes + skip_value_len - bytes_read);
//                         // Since entry spans, we're done with this page
//                         break;
//                     } else {
//                         // Value varint is in current page
//                         auto [skip_value_len, skip_value_len_bytes] = DecodeVarint(page_buffer + value_varint_pos, bytes_read - value_varint_pos);
//                         if (skip_value_len_bytes == 0) {
//                             break;
//                         }
                        
//                         size_t value_data_start = value_varint_pos + skip_value_len_bytes;
//                         size_t value_end = value_data_start + skip_value_len;
                        
//                         if (value_end > static_cast<size_t>(bytes_read)) {
//                             // Value spans - skip to next page
//                             pos = bytes_read;
//                             break;
//                         } else {
//                             // Entry fits in current page
//                             pos = value_end;
//                         }
//                     }
//                 }
                
//                 // Free aligned buffer after searching this page (if not already freed)
//                 if (!buffer_freed) {
//                     free(aligned_buffer_raw);
//                 }
//             }
            
//             // If we need to exit bucket, break out of bucket loop
//             if (should_exit_bucket) {
//                 break;
//             }
//         }
        
//         if (debug && call_num == 10) {
//             // Print summary after 10 calls
//             std::cout << "\n[Get Debug Summary]" << std::endl;
//             std::cout << "  Total Get calls: " << get_call_count.load() << std::endl;
//             std::cout << "  Memtable checks: " << memtable_checks.load() << std::endl;
//             std::cout << "  Bucket iterations: " << bucket_iterations.load() << std::endl;
//             std::cout << "  Candidate pages found: " << candidate_pages_found.load() << std::endl;
//             std::cout << "  Files opened: " << files_opened.load() << std::endl;
//             std::cout << "  Files failed: " << files_failed.load() << std::endl;
//             std::cout << "  Pages read: " << pages_read.load() << std::endl;
//             std::cout << "  Pages searched: " << pages_searched.load() << std::endl;
//             std::cout << std::endl;
//         }
//     }
    
//     // Key not found
//     if (debug) {
//         std::cout << "[Get #" << call_num << "] Key not found" << std::endl;
//     }
//     return false;
// }

// Helper function to read a page from a bucket by page index
// Computes SSTable path and page offset automatically from metadata
// aligned_buffer must be a pre-allocated 4096-byte aligned buffer
// Caller must already have metadata locked
bool Database::ReadBucketPage(
    const BucketMetadata& metadata,
    size_t page_index,
    void* aligned_buffer,
    ssize_t* bytes_read_out,
    bool check_valid
) {
    // Check if page index is within bounds
    if (page_index >= metadata.num_pages()) {
        std::cerr << "Invalid page index: " << page_index << " (line " << __LINE__ << ")" << std::endl;
        return false;  // Invalid page
    }
    // Optionally check if page is marked as valid (skip for value continuation pages)
    if (check_valid && !metadata.is_page_valid(page_index)) {
        std::cerr << "Invalid page index: " << page_index << " (not marked as valid, line " << __LINE__ << ")" << std::endl;
        return false;  // Invalid page
    }

    // Compute SSTable path and page offset
    std::string sstable_path = metadata.get_sstable_path(page_index, config_.data_directory);
    size_t page_offset_in_sstable = metadata.get_page_offset_in_sstable(page_index);

    // Open SSTable file
    int fd = open(sstable_path.c_str(), O_RDONLY | O_DIRECT);
    if (fd < 0) {
        std::cerr << "Failed to open SSTable file " << sstable_path << " (line " << __LINE__ << ")" << std::endl;
        return false;
    }
    
    // Seek to the correct page offset
    off_t seek_offset = static_cast<off_t>(page_offset_in_sstable * 4096);
    if (lseek(fd, seek_offset, SEEK_SET) < 0) {
        std::cerr << "Failed to seek to page offset: " << seek_offset << " (line " << __LINE__ << ")" << std::endl;
        close(fd);
        return false;
    }
    
    // Read the page into the pre-allocated aligned buffer
    ssize_t bytes_read = read(fd, aligned_buffer, 4096);
    close(fd);
    
    if (bytes_read < 0) {
        std::cerr << "Failed to read page: " << bytes_read << " (line " << __LINE__ << ")" << std::endl;
        return false;
    }
    
    // Set output parameters
    *bytes_read_out = bytes_read;
    return true;
}

bool Database::Get(const uint8_t* key, size_t key_len,
                   std::vector<uint8_t>& value_out,
                   std::error_code& error) {
    error = std::error_code{};
    std::vector<uint8_t> key_vec(key, key + key_len);
    
    // First, check memtables (newest first)
    {
        std::lock_guard<std::mutex> lock(active_set_mutex_);
        if (active_memtable_set_) {
            auto memtables = active_memtable_set_->GetMemtables();
            // memtable_checks.fetch_add(memtables.size());
            // if (debug) {
            //     std::cout << "[Get #" << call_num << "] Checking " << memtables.size() << " memtables" << std::endl;
            // }
            // Iterate in reverse order (newest memtable first)
            for (auto it = memtables.rbegin(); it != memtables.rend(); ++it) {
                Memtable* memtable = *it;
                if (memtable->Get(key, key_len, value_out)) {
                    // if (debug) {
                    //     std::cout << "[Get #" << call_num << "] Found in memtable!" << std::endl;
                    // }
                    return true;
                }
            }
        }
        //  else {
        //     if (debug) {
        //         std::cout << "[Get #" << call_num << "] No active memtable set" << std::endl;
        //     }
        // }
    }
    
    // If not found in memtables, check SSTables (buckets)
    // Iterate buckets from most recent to least recent
    {
        std::lock_guard<std::mutex> timestamps_lock(bucket_timestamps_mutex_);
        std::lock_guard<std::mutex> metadata_lock(bucket_metadata_mutex_);
        
        std::cout << "key: ";
        for (size_t i = 0; i < key_len; i++) {
            // Print as 2-character hex with leading zeros
            std::cout << std::hex << std::setfill('0') << std::setw(2) << static_cast<unsigned int>(key_vec[i]);
        }
        std::cout << std::dec << std::endl;
        for (auto it = buckets_by_timestamp_.rbegin(); it != buckets_by_timestamp_.rend(); ++it) {
            const std::string& bucket_id = it->second;
            auto metadata_it = bucket_metadata_.find(bucket_id);
            const BucketMetadata& metadata = metadata_it->second;
            
            size_t candidate_page = metadata.find_candidate_page(key_vec);
            if (candidate_page == SIZE_MAX) {
                continue;  // Key not found in this bucket
            }

            std::cout << "Found candidate page: " << candidate_page << " for key (first 2 bytes: " 
                      << std::hex << std::setfill('0') << std::setw(2) << static_cast<unsigned int>(key_vec[0])
                      << std::setw(2) << static_cast<unsigned int>(key_vec[1]) << std::dec << ")" << std::endl;

            // Iterate through pages, starting from the candidate page,
            // continuing until the key is found or the end of the
            // page is reached
            
                void* aligned_buffer_raw = nullptr;
                if (posix_memalign(&aligned_buffer_raw, 4096, 4096) != 0) {
                std::cerr << "Failed to allocate aligned buffer" << std::endl;
                error = std::error_code(errno, std::generic_category());
                return false;
                }
                uint8_t* page_buffer = static_cast<uint8_t*>(aligned_buffer_raw);
            ssize_t bytes_read = 0;

            size_t cur_page_index = candidate_page;
            
            std::cout << "Starting search in page: " << cur_page_index << std::endl;

            // bool still_searching = true;
            if (!ReadBucketPage(metadata, cur_page_index, page_buffer, &bytes_read)) {
                std::cerr << "Failed to read bucket page (line " << __LINE__ << ")" << std::endl;
                std::cerr << "cur_page_index: " << cur_page_index << " " << bytes_read << std::endl;
                error = std::error_code(errno, std::generic_category());
                return false;
            }
            cur_page_index++;

            // Decode start position of page's first key
            uint16_t start_pos = page_buffer[0] << 8 | page_buffer[1];
            size_t offset = start_pos;

            std::cout << "start_pos: " << start_pos << std::endl;

            bool exited_first_page = false;

            // while (still_searching) {
            while (true) {
                bool loading_varint = true;
                uint32_t cur_key_len = 0;
                while (loading_varint) {
                    if (offset >= 4096) {
                        // Check if we've reached the end of valid pages
                        if (cur_page_index >= metadata.num_pages()) {
                            // No more pages, key not found
                            break;
                        }
                        if (!ReadBucketPage(metadata, cur_page_index, page_buffer, &bytes_read)) {
                            std::cerr << "Failed to read bucket page (line " << __LINE__ << ")" << std::endl;
                            error = std::error_code(errno, std::generic_category());
                            return false;
                        }
                        cur_page_index++;
                        offset = 2;
                        exited_first_page = true;
                    }

                    cur_key_len = cur_key_len << 7 | (page_buffer[offset] & 0x7F);
                    if (!(page_buffer[offset] & 0x80)) {
                        loading_varint = false;
                    }
                    offset++;
                }

                if (cur_key_len != key_len) {
                    // Skip this key and value, then continue searching
                    offset += cur_key_len;
                            
                    loading_varint = true;
                    uint32_t cur_val_len = 0;
                    while (loading_varint) {
                        // Break if we've reached the end of the page
                        if (offset >= 4096) {
                            // Need to read next page to continue
                            if (cur_page_index >= metadata.num_pages()) {
                                // No more pages, key not found
                                break;
                            }
                            if (!ReadBucketPage(metadata, cur_page_index, page_buffer, &bytes_read)) {
                                // No more pages, key not found
                                error = std::error_code(errno, std::generic_category());
                                return false;
                            }
                            cur_page_index++;
                            offset = 2;
                            exited_first_page = true;
                        }
                            
                        cur_val_len = cur_val_len << 7 | (page_buffer[offset] & 0x7F);
                        if (!(page_buffer[offset] & 0x80)) {
                            loading_varint = false;
                        }
                        offset++;
                    }

                    offset += cur_val_len;

                    if (offset >= 4096) {
                        // Need to read next page
                        if (cur_page_index >= metadata.num_pages()) {
                            // No more pages, key not found
                            break;
                        }
                        if (!ReadBucketPage(metadata, cur_page_index, page_buffer, &bytes_read)) {
                            // No more pages, key not found
                            error = std::error_code(errno, std::generic_category());
                            return false;
                        }
                        cur_page_index++;
                        offset = 2;
                        exited_first_page = true;
                    }
                    // Continue to next iteration to check next key
                    continue;
                } else {
                    // Key lengths match - need to check for matching key
                    uint32_t key_cmp_offset = 0;
                    bool key_matches = true;
                    int iters = 0;
                    while (key_cmp_offset < key_len) {
                        iters++;
                        uint32_t bytes_to_cmp = std::min(key_len - key_cmp_offset, 4096 - offset);
                        
                        std::cout << "iter: " << iters << "; offset: " << offset << "; bytes to cmp: " << bytes_to_cmp << std::endl;
                        if (memcmp(key + key_cmp_offset, page_buffer + offset, bytes_to_cmp) != 0) {
                            offset += bytes_to_cmp;
                            key_matches = false;
                            std::cout << "key mismatch at iter " << iters << std::endl;
                                break;
                            }
                        offset += bytes_to_cmp;
                        key_cmp_offset += bytes_to_cmp;

                        if (offset >= 4096) {
                            exited_first_page = true;
                            std::cout << "reading next page - page index: " << cur_page_index << std::endl;
                            if (!ReadBucketPage(metadata, cur_page_index, page_buffer, &bytes_read)) {
                                std::cerr << "Failed to read bucket page (line " << __LINE__ << ")" << std::endl;
                                std::cerr << "cur_page_index: " << cur_page_index << " " << bytes_read << std::endl;
                                error = std::error_code(errno, std::generic_category());
                                return false;
                            }
                            cur_page_index++;
                            offset = 2;
                        }
                    }

                    if (key_matches) {
                        loading_varint = true;
                        uint32_t cur_val_len = 0;
                        while (loading_varint) {
                            // Break if we've reached the end of the page
                            if (offset >= 4096) {
                            break;
                        }

                            cur_val_len = cur_val_len << 7 | (page_buffer[offset] & 0x7F);
                            if (!(page_buffer[offset] & 0x80)) {
                                loading_varint = false;
                            }
                            offset++;
                        }

                        std::vector<uint8_t> value_buf(cur_val_len);
                        uint32_t val_read_offset = 0;
                        while (val_read_offset < cur_val_len) {
                            uint32_t bytes_to_read = std::min(static_cast<uint32_t>(cur_val_len - val_read_offset), static_cast<uint32_t>(4096 - offset));
                            std::memcpy(value_buf.data() + val_read_offset, page_buffer + offset, bytes_to_read);
                            val_read_offset += bytes_to_read;
                            offset += bytes_to_read;

                            // Check if we've finished reading the value
                            if (val_read_offset >= cur_val_len) {
                                // Value is complete, we're done
                                break;
                            }

                            // Value is not complete yet, check if we need to read the next page
                            if (offset >= 4096) {
                                // Try to read the next page (even if not marked as valid, since values can span pages)
                                // Only check if we're beyond the total page count
                                if (cur_page_index >= metadata.num_pages()) {
                                    // We've reached the end of all pages, but value is incomplete
                                    std::cerr << "Value incomplete: read " << val_read_offset << " of " << cur_val_len << " bytes (line " << __LINE__ << ")" << std::endl;
                                    error = std::error_code(EIO, std::generic_category());
                                    return false;
                                }
                                // Try to read the next page (don't check is_page_valid - values can span to non-valid pages)
                                if (!ReadBucketPage(metadata, cur_page_index, page_buffer, &bytes_read, false)) {
                                    // If read fails, check if it's because page is invalid or doesn't exist
                                    std::cerr << "Failed to read bucket page (line " << __LINE__ << ")" << std::endl;
                                    std::cerr << "cur_page_index: " << cur_page_index << " " << bytes_read << std::endl;
                                    error = std::error_code(errno, std::generic_category());
                                    return false;
                                }
                                cur_page_index++;
                                offset = 2;
                            }
                        }

                        free(aligned_buffer_raw);
                        value_out = std::move(value_buf);
                        return true;
                    } else {
                        if (exited_first_page) {
                            break;
                        } else {
                            loading_varint = true;
                            uint32_t cur_val_len = 0;
                            while (loading_varint) {
                                // Break if we've reached the end of the page
                                if (offset >= 4096) {
                            break;
                        }
                        
                                cur_val_len = cur_val_len << 7 | (page_buffer[offset] & 0x7F);
                                if (!(page_buffer[offset] & 0x80)) {
                                    loading_varint = false;
                                }
                                offset++;
                            }

                            offset += cur_val_len;

                            if (offset >= 4096) {
                            break;
                        }
                        }
                    }
                }
            }
                free(aligned_buffer_raw);
        }

        // Key was not found in any bucket (this is normal, not an error)
        return false;
    }
}

size_t Database::GetActiveMemtableCount() const {
    std::lock_guard<std::mutex> lock(active_set_mutex_);
    if (active_memtable_set_) {
        return active_memtable_set_->GetCount();
    }
    return 0;
}

size_t Database::GetFlushQueueSize() const {
    std::lock_guard<std::mutex> lock(flush_queue_mutex_);
    return flush_queue_.size();
}

void Database::ForceFlush() {
    // Flush WAL first to ensure all writes are in memtables
    if (wal_) {
        wal_->Flush();
    }
    
    // Lock active set and move to flush queue if it exists and has data
    {
        std::lock_guard<std::mutex> lock(active_set_mutex_);
        if (active_memtable_set_) {
            // Check if any memtables have data
            auto memtables = active_memtable_set_->GetMemtables();
            bool has_data = false;
            for (Memtable* memtable : memtables) {
                if (memtable->GetSize() > 0) {
                    has_data = true;
                    break;
                }
            }
            
            // Also check if WAL has buffered data or if WAL file exists (even if empty)
            std::string wal_file_path;
            bool wal_has_data = false;
            {
                std::lock_guard<std::mutex> wal_lock(wal_mutex_);
                if (wal_) {
                    wal_has_data = (wal_->GetBufferedEntries() > 0 || wal_->GetBufferedBytes() > 0);
                    wal_file_path = current_wal_file_path_;
                    
                    // Also check if WAL file exists and has content (even if buffer is empty)
                    if (!wal_has_data && !wal_file_path.empty()) {
                        std::error_code ec;
                        if (std::filesystem::exists(wal_file_path, ec)) {
                            auto file_size = std::filesystem::file_size(wal_file_path, ec);
                            // WAL file has header (8 bytes) + potentially footer (16 bytes)
                            // If larger than just header, it has data
                            if (!ec && file_size > 8) {
                                wal_has_data = true;
                            }
                        }
                    }
                }
            }
            
            if (has_data || wal_has_data) {
                // Lock the set to prevent new writes
                active_memtable_set_->Lock();
                
                // Move to flush queue with its WAL file path
                {
                    std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
                    flush_queue_.push({active_memtable_set_, wal_file_path});
                    active_memtable_set_ = nullptr;  // Transfer ownership to queue
                }
                
                // Create new active MemtableSet
                active_memtable_set_ = new MemtableSet(
                    config_.num_memtables,
                    config_.max_memtable_size
                );
                // Create a new WAL for the new memtable set
                CreateNewWAL();
            } else if (!wal_file_path.empty()) {
                // WAL file exists but is empty (only header), delete it
                std::error_code ec;
                std::filesystem::remove(wal_file_path, ec);
            }
        }
    }
    
    // Wait for all flush threads to process the queue and complete in-flight flushes
    std::unique_lock<std::mutex> lock(flush_complete_mutex_);
    flush_complete_cv_.wait(lock, [this] {
        std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
        return flush_queue_.empty() && in_flight_flushes_.load(std::memory_order_relaxed) == 0;
    });
    
    // Clean up active memtable set if it still exists
    {
        std::lock_guard<std::mutex> active_lock(active_set_mutex_);
        if (active_memtable_set_) {
            delete active_memtable_set_;
            active_memtable_set_ = nullptr;
        }
    }
    
    // Clean up any remaining items in flush queue (should be empty, but be safe)
    {
        std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
        while (!flush_queue_.empty()) {
            auto& front = flush_queue_.front();
            if (front.first) {
                delete front.first;
            }
            flush_queue_.pop();
        }
    }
}

void Database::Shutdown() {
    // Set shutdown flag
    shutdown_flag_.store(true);
    
    // Flush WAL
    if (wal_) {
        wal_->Flush();
    }
    
    // Wait for all flush threads to complete
    for (auto& thread : flush_threads_) {
        if (thread.joinable()) {
            thread.join();
        }
    }
    
    // Process any remaining flush queue items
    while (true) {
        MemtableSet* memtable_set = nullptr;
        std::string wal_file_path;
        {
            std::lock_guard<std::mutex> lock(flush_queue_mutex_);
            if (flush_queue_.empty()) {
                break;
            }
            auto& front = flush_queue_.front();
            memtable_set = front.first;
            wal_file_path = front.second;
            flush_queue_.pop();
            in_flight_flushes_.fetch_add(1, std::memory_order_relaxed);
        }
        if (memtable_set) {
            FlushMemtableSet(memtable_set, wal_file_path);
            
            // Decrement in-flight counter and notify waiters
            {
                std::lock_guard<std::mutex> lock(flush_complete_mutex_);
                in_flight_flushes_.fetch_sub(1, std::memory_order_relaxed);
                flush_complete_cv_.notify_all();
            }
        }
    }
}

void Database::EnsureActiveMemtableSet() {
    std::lock_guard<std::mutex> lock(active_set_mutex_);
    if (!active_memtable_set_) {
        active_memtable_set_ = new MemtableSet(
            config_.num_memtables,
            config_.max_memtable_size
        );
        // Create a new WAL for this memtable set
        CreateNewWAL();
    }
}

void Database::TriggerFlushIfNeeded() {
    std::lock_guard<std::mutex> lock(active_set_mutex_);
    
    // Check if all memtables are full
    if (!active_memtable_set_ || !active_memtable_set_->AreAllFull()) {
        return;
    }
    
    // Lock the MemtableSet to prevent new writes
    active_memtable_set_->Lock();
    
    // Capture the WAL file path for this memtable set before creating a new one
    std::string wal_file_path;
    {
        std::lock_guard<std::mutex> wal_lock(wal_mutex_);
        wal_file_path = current_wal_file_path_;
    }
    
    // Move to flush queue with its WAL file path
    {
        std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
        flush_queue_.push({active_memtable_set_, wal_file_path});
        active_memtable_set_ = nullptr;  // Transfer ownership to queue
    }
    
    // Create new active MemtableSet
    active_memtable_set_ = new MemtableSet(
        config_.num_memtables,
        config_.max_memtable_size
    );
    // Create a new WAL for the new memtable set
    CreateNewWAL();
}

void Database::FlushWorkerThread() {
    while (!shutdown_flag_.load(std::memory_order_acquire)) {
        MemtableSet* memtable_set = nullptr;
        std::string wal_file_path;
        
        // Lock queue, pop first element, unlock (minimize lock hold time)
        {
            std::lock_guard<std::mutex> lock(flush_queue_mutex_);
            if (!flush_queue_.empty()) {
                auto& front = flush_queue_.front();
                memtable_set = front.first;
                wal_file_path = front.second;
                flush_queue_.pop();
                in_flight_flushes_.fetch_add(1, std::memory_order_relaxed);
            }
        }
        
        // If we got a memtable set, flush it (without holding the lock)
        if (memtable_set) {
            FlushMemtableSet(memtable_set, wal_file_path);
            
            // Decrement in-flight counter and notify waiters
            {
                std::lock_guard<std::mutex> lock(flush_complete_mutex_);
                in_flight_flushes_.fetch_sub(1, std::memory_order_relaxed);
                flush_complete_cv_.notify_all();
            }
        } else {
            // No work available, sleep briefly to avoid busy-waiting
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
}

void Database::FlushMemtableSet(MemtableSet* memtable_set, const std::string& wal_file_path) {
    if (!memtable_set) {
        return;
    }
    
    // Get all memtables from the set
    std::vector<Memtable*> memtables = memtable_set->GetMemtables();
    
    if (memtables.empty()) {
        delete memtable_set;
        return;
    }
    
    // Generate a unique bucket ID for this flush
    uint64_t bucket_id_num = next_bucket_id_.fetch_add(1, std::memory_order_relaxed);
    std::string bucket_id = "bucket-" + std::to_string(bucket_id_num);
    
    // No need to swap buffers - the MemtableSet is locked and no new writes
    // will occur, so we can flush directly from the secondary buffer
    
    // Call FlushMemtables with bucket_id, data_directory, pages_before_flush, and chunk_num_pages
    std::error_code error;
    auto metadata_opt = FlushMemtables(memtables, bucket_id, config_.data_directory, config_.pages_before_flush, config_.chunk_num_pages, config_.zstd_compression_level, trl_map_.get(), error);
    
    // If flush succeeded, add BucketMetadata to in-memory map and delete the WAL file
    if (!error && metadata_opt.has_value()) {
        // Record bucket creation timestamp
        uint64_t timestamp = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        SaveBucketTimestamp(bucket_id, timestamp);
        
        // Add BucketMetadata to in-memory map
        {
            std::lock_guard<std::mutex> lock(bucket_metadata_mutex_);
            bucket_metadata_[bucket_id] = std::move(*metadata_opt);
        }
        
        // Delete the WAL file for this memtable set
        if (!wal_file_path.empty()) {
            std::error_code ec;
            std::filesystem::remove(wal_file_path, ec);
            // Ignore errors - file might already be deleted or not exist
        }
    }
    
    // Explicitly delete the MemtableSet after flush completes
    delete memtable_set;
    
    // TODO: Handle error appropriately (log, metrics, etc.)
    if (error) {
        // For now, we'll just continue - in production we'd want proper error handling
    }
}

void Database::CreateNewWAL() {
    std::lock_guard<std::mutex> lock(wal_mutex_);
    
    // Flush and close the old WAL if it exists
    if (wal_) {
        wal_->Flush();
        wal_.reset();
    }
    
    // Check if we should reuse an existing empty WAL file
    if (!current_wal_file_path_.empty() && std::filesystem::exists(current_wal_file_path_)) {
        auto range = WAL::ReadSequenceNumberRange(current_wal_file_path_);
        if (range.first == 0 && range.second == 0) {
            // Reuse the empty WAL file
            WALConfig wal_config;
            wal_config.max_bytes_threshold = config_.wal_max_bytes_threshold;
            wal_config.max_entries_threshold = config_.wal_max_entries_threshold;
            wal_config.num_memtables = config_.num_memtables;
            wal_config.wal_file_path = current_wal_file_path_;
            wal_ = std::make_unique<WAL>(wal_config);
            return;
        }
    }
    
    // Generate a new WAL file path with sequential ID
    uint64_t wal_id = next_wal_id_.fetch_add(1, std::memory_order_relaxed);
    current_wal_file_path_ = config_.data_directory + "/wal-" + std::to_string(wal_id) + ".wal";
    
    // Create new WAL
    WALConfig wal_config;
    wal_config.max_bytes_threshold = config_.wal_max_bytes_threshold;
    wal_config.max_entries_threshold = config_.wal_max_entries_threshold;
    wal_config.num_memtables = config_.num_memtables;
    wal_config.wal_file_path = current_wal_file_path_;
    wal_ = std::make_unique<WAL>(wal_config);
}

void Database::LoadWALMetadata() {
    std::lock_guard<std::mutex> lock(wal_metadata_mutex_);
    
    uint64_t max_wal_id = 0;
    std::string highest_wal_path;
    bool highest_wal_is_empty = false;
    
    // Scan data directory for .wal files
    try {
        for (const auto& entry : std::filesystem::directory_iterator(config_.data_directory)) {
            if (entry.is_regular_file() && entry.path().extension() == ".wal") {
                std::string wal_file_path = entry.path().string();
                std::string filename = entry.path().filename().string();
                
                // Extract WAL ID from filename (e.g., "wal-7.wal" -> 7)
                // Format: "wal-<id>.wal"
                size_t dash_pos = filename.find('-');
                size_t dot_pos = filename.find('.');
                if (dash_pos != std::string::npos && dot_pos != std::string::npos) {
                    try {
                        uint64_t wal_id = std::stoull(filename.substr(dash_pos + 1, dot_pos - dash_pos - 1));
                        if (wal_id >= max_wal_id) {
                            // Check if this is the highest WAL file and if it's empty
                            auto range = WAL::ReadSequenceNumberRange(wal_file_path);
                            bool is_empty = (range.first == 0 && range.second == 0);
                            
                            if (wal_id > max_wal_id || (wal_id == max_wal_id && is_empty)) {
                                max_wal_id = wal_id;
                                highest_wal_path = wal_file_path;
                                highest_wal_is_empty = is_empty;
                            }
                            
                            // Add to metadata if it has valid data
                            if (range.first > 0 || range.second > 0) {
                                wal_metadata_[wal_file_path] = range;
                            }
                        } else {
                            // Still check and add to metadata if it has valid data
                            auto range = WAL::ReadSequenceNumberRange(wal_file_path);
                            if (range.first > 0 || range.second > 0) {
                                wal_metadata_[wal_file_path] = range;
                            }
                        }
                    } catch (...) {
                        // Skip invalid WAL IDs
                        continue;
                    }
                }
            }
        }
        
        // Set next_wal_id_ based on whether the highest WAL is empty
        if (max_wal_id > 0 || !wal_metadata_.empty()) {
            if (highest_wal_is_empty && !highest_wal_path.empty()) {
                // Reuse the empty WAL file
                next_wal_id_.store(max_wal_id, std::memory_order_relaxed);
                // Store the path so CreateNewWAL can reuse it
                {
                    std::lock_guard<std::mutex> wal_lock(wal_mutex_);
                    current_wal_file_path_ = highest_wal_path;
                }
            } else {
                // Create a new WAL file
                next_wal_id_.store(max_wal_id + 1, std::memory_order_relaxed);
            }
        }
    } catch (const std::filesystem::filesystem_error&) {
        // Directory might not exist yet, that's okay
    }
}

void Database::UpdateWALMetadata(const std::string& wal_file_path, uint64_t first_seq, uint64_t last_seq) {
    std::lock_guard<std::mutex> lock(wal_metadata_mutex_);
    wal_metadata_[wal_file_path] = {first_seq, last_seq};
}

void Database::LoadBucketMetadata() {
    std::lock_guard<std::mutex> lock(bucket_metadata_mutex_);
    
    uint64_t max_bucket_id = 0;
    
    // Scan data directory for .bmeta files
    try {
        std::set<std::string> bucket_ids;
        
        for (const auto& entry : std::filesystem::directory_iterator(config_.data_directory)) {
            if (entry.is_regular_file() && entry.path().extension() == ".bmeta") {
                std::string filename = entry.path().filename().string();
                // Extract bucket ID (e.g., "bucket-0.bmeta" -> "bucket-0")
                std::string bucket_id = filename.substr(0, filename.length() - 6);  // Remove ".bmeta"
                bucket_ids.insert(bucket_id);
                
                // Extract bucket ID number (e.g., "bucket-6" -> 6)
                size_t dash_pos = bucket_id.find('-');
                if (dash_pos != std::string::npos) {
                    try {
                        uint64_t bucket_id_num = std::stoull(bucket_id.substr(dash_pos + 1));
                        if (bucket_id_num > max_bucket_id) {
                            max_bucket_id = bucket_id_num;
                        }
                    } catch (...) {
                        // Skip invalid bucket IDs
                    }
                }
            }
        }
        
        // Load metadata for each bucket
        for (const auto& bucket_id : bucket_ids) {
            BucketMetadata metadata;
            std::error_code error = metadata.load_from_disk(config_.data_directory, bucket_id);
            if (!error) {
                bucket_metadata_[bucket_id] = std::move(metadata);
            }
        }
        
        // Set next_bucket_id_ to continue from the highest existing bucket ID
        if (max_bucket_id > 0 || !bucket_metadata_.empty()) {
            next_bucket_id_.store(max_bucket_id + 1, std::memory_order_relaxed);
        }
    } catch (const std::filesystem::filesystem_error&) {
        // Directory might not exist yet, that's okay
    }
}

void Database::PrintBucketStats() const {
    std::lock_guard<std::mutex> lock(bucket_metadata_mutex_);
    
    if (bucket_metadata_.empty()) {
        std::cout << "No buckets found in data directory." << std::endl;
        return;
    }
    
    std::cout << "\n=== Bucket Metadata Summary ===" << std::endl;
    std::cout << "Total buckets: " << bucket_metadata_.size() << std::endl;
    std::cout << std::endl;
    
    for (const auto& [bucket_id, metadata] : bucket_metadata_) {
        std::cout << "Bucket: " << bucket_id << std::endl;
        std::cout << "  Bucket number: " << metadata.bucket_number << std::endl;
        std::cout << "  Prefix length: " << metadata.prefix_length << " bytes" << std::endl;
        std::cout << "  Total pages: " << metadata.num_pages() << std::endl;
        
        // Count valid pages
        size_t valid_pages = 0;
        for (size_t i = 0; i < metadata.num_pages(); ++i) {
            if (metadata.is_page_valid(i)) {
                valid_pages++;
            }
        }
        std::cout << "  Valid pages: " << valid_pages << " / " << metadata.num_pages() << std::endl;
        
        // Count SSTables
        std::cout << "  SSTables: " << metadata.sstable_ids.size() << std::endl;
        if (!metadata.sstable_ids.empty()) {
            std::cout << "    SSTable IDs: ";
            for (size_t i = 0; i < metadata.sstable_ids.size(); ++i) {
                std::cout << std::hex << metadata.sstable_ids[i];
                if (i < metadata.sstable_ids.size() - 1) {
                    std::cout << ", ";
                }
            }
            std::cout << std::dec << std::endl;
        }
        
        // Calculate memory usage
        size_t fence_pointers_size = metadata.fence_pointers_raw.size();
        size_t valid_pages_size = metadata.valid_pages_bitmap.size();
        size_t sstable_ids_size = metadata.sstable_ids.size() * sizeof(uint64_t);
        
        // Calculate chunk-related memory usage and statistics
        size_t chunks_size = 0;
        uint64_t total_separators = 0;
        uint64_t total_compressed_size = 0;
        uint64_t total_uncompressed_size = 0;
        for (const auto& chunk : metadata.chunks) {
            chunks_size += sizeof(chunk.start_page_index) + sizeof(chunk.end_page_index) + 
                          sizeof(chunk.num_separators) +
                          sizeof(chunk.compressed_size) + chunk.compressed_data.size();
            total_separators += static_cast<uint64_t>(chunk.num_separators);
            total_compressed_size += chunk.compressed_data.size();
            
            // Get uncompressed size using ZSTD
            unsigned long long uncompressed_size = ZSTD_getFrameContentSize(
                chunk.compressed_data.data(), 
                chunk.compressed_data.size()
            );
            if (uncompressed_size != ZSTD_CONTENTSIZE_ERROR && uncompressed_size != ZSTD_CONTENTSIZE_UNKNOWN) {
                total_uncompressed_size += uncompressed_size;
            }
        }
        size_t chunk_separators_size = 0;
        for (const auto& sep : metadata.chunk_separators) {
            chunk_separators_size += sep.size();
        }
        
        // Print chunk statistics
        std::cout << "  Chunks: " << metadata.chunks.size() << std::endl;
        if (!metadata.chunks.empty()) {
            std::cout << "    Total separators (across all chunks): " << total_separators << std::endl;
            std::cout << "    Inter-chunk separators: " << metadata.chunk_separators.size() << std::endl;
            std::cout << "    Compressed chunk data: " << total_compressed_size << " bytes (" 
                      << (total_compressed_size / 1024.0) << " KB)" << std::endl;
            if (total_uncompressed_size > 0) {
                std::cout << "    Uncompressed chunk data: " << total_uncompressed_size << " bytes (" 
                          << (total_uncompressed_size / 1024.0) << " KB)" << std::endl;
                double compression_ratio = (1.0 - static_cast<double>(total_compressed_size) / total_uncompressed_size) * 100.0;
                std::cout << "    Compression ratio: " << std::fixed << std::setprecision(2) 
                          << compression_ratio << "%" << std::endl;
            }
        }
        
        size_t total_size = fence_pointers_size + valid_pages_size + sstable_ids_size + 
                           chunks_size + chunk_separators_size;
        
        std::cout << "  Memory usage:" << std::endl;
        std::cout << "    Fence pointers: " << fence_pointers_size << " bytes (" 
                  << (fence_pointers_size / 1024.0) << " KB)" << std::endl;
        std::cout << "    Valid pages bitmap: " << valid_pages_size << " bytes (" 
                  << (valid_pages_size / 1024.0) << " KB)" << std::endl;
        std::cout << "    Chunks: " << chunks_size << " bytes (" 
                  << (chunks_size / 1024.0) << " KB)" << std::endl;
        std::cout << "    Chunk separators: " << chunk_separators_size << " bytes (" 
                  << (chunk_separators_size / 1024.0) << " KB)" << std::endl;
        std::cout << "    SSTable IDs: " << sstable_ids_size << " bytes (" 
                  << (sstable_ids_size / 1024.0) << " KB)" << std::endl;
        std::cout << "    Total: " << total_size << " bytes (" 
                  << (total_size / 1024.0) << " KB, " 
                  << (total_size / (1024.0 * 1024.0)) << " MB)" << std::endl;
        
        std::cout << std::endl;
    }
}

void Database::LoadBucketTimestamps() {
    std::lock_guard<std::mutex> lock(bucket_timestamps_mutex_);
    
    std::string timestamps_file = config_.data_directory + "/bucket_timestamps.meta";
    std::ifstream file(timestamps_file, std::ios::binary);
    
    if (!file.is_open()) {
        // File doesn't exist yet, that's okay (first run)
        return;
    }
    
    // Read entries: [bucket_id_length: uint8_t][bucket_id: string][timestamp: uint64_t]
    while (file.good()) {
        uint8_t bucket_id_len;
        file.read(reinterpret_cast<char*>(&bucket_id_len), sizeof(bucket_id_len));
        
        if (file.eof() || !file.good()) {
            break;
        }
        
        if (bucket_id_len == 0) {
            // Invalid length (empty bucket ID), skip this entry
            break;
        }
        
        std::string bucket_id(bucket_id_len, '\0');
        file.read(&bucket_id[0], bucket_id_len);
        
        if (!file.good()) {
            break;
        }
        
        uint64_t timestamp;
        file.read(reinterpret_cast<char*>(&timestamp), sizeof(timestamp));
        
        if (!file.good()) {
            break;
        }
        
        // Update both structures
        // If bucket already exists, remove old entry from btree_map first
        auto lookup_it = bucket_timestamps_lookup_.find(bucket_id);
        if (lookup_it != bucket_timestamps_lookup_.end()) {
            // Remove old entry from btree_map
            buckets_by_timestamp_.erase(lookup_it->second);
        }
        
        // Insert/update in both structures
        buckets_by_timestamp_[timestamp] = bucket_id;
        bucket_timestamps_lookup_[bucket_id] = timestamp;
    }
}

void Database::SaveBucketTimestamp(const std::string& bucket_id, uint64_t timestamp) {
    std::lock_guard<std::mutex> lock(bucket_timestamps_mutex_);
    
    // If bucket already exists, remove old entry from btree_map first
    auto lookup_it = bucket_timestamps_lookup_.find(bucket_id);
    if (lookup_it != bucket_timestamps_lookup_.end()) {
        // Remove old entry from btree_map
        buckets_by_timestamp_.erase(lookup_it->second);
    }
    
    // Insert/update in both structures
    buckets_by_timestamp_[timestamp] = bucket_id;
    bucket_timestamps_lookup_[bucket_id] = timestamp;
    
    // Append to file: [bucket_id_length: uint8_t][bucket_id: string][timestamp: uint64_t]
    std::string timestamps_file = config_.data_directory + "/bucket_timestamps.meta";
    std::ofstream file(timestamps_file, std::ios::binary | std::ios::app);
    
    if (!file.is_open()) {
        // Couldn't open file for writing - log error but don't fail
        return;
    }
    
    uint8_t bucket_id_len = static_cast<uint8_t>(bucket_id.length());
    file.write(reinterpret_cast<const char*>(&bucket_id_len), sizeof(bucket_id_len));
    file.write(bucket_id.c_str(), bucket_id_len);
    file.write(reinterpret_cast<const char*>(&timestamp), sizeof(timestamp));
    
    // Flush to ensure data is written
    file.flush();
}

std::vector<std::string> Database::GetBucketsByRecency() const {
    std::lock_guard<std::mutex> timestamps_lock(bucket_timestamps_mutex_);
    std::lock_guard<std::mutex> metadata_lock(bucket_metadata_mutex_);
    
    // Iterate btree_map in reverse (newest timestamps first)
    std::vector<std::string> result;
    result.reserve(buckets_by_timestamp_.size());
    
    for (auto it = buckets_by_timestamp_.rbegin(); it != buckets_by_timestamp_.rend(); ++it) {
        const std::string& bucket_id = it->second;
        // Only include buckets that have metadata loaded
        if (bucket_metadata_.find(bucket_id) != bucket_metadata_.end()) {
            result.push_back(bucket_id);
        }
    }
    
    return result;
}

} // namespace axiom

