// #include "flush.h"
// #include "varint.h"
// #include <fstream>
// #include <algorithm>
// #include <vector>

// namespace axiom {

// // void FlushMemtables(const std::vector<Memtable*>& memtables,
// //                      const std::string& block_file_path,
// //                      const std::string& meta_file_path,
// //                      size_t pages_before_flush) {
// //     if (memtables.empty()) {
// //         return;
// //     }
    
// //     // Type alias for btree iterator
// //     using BtreeIterator = absl::btree_map<std::vector<uint8_t>, MemtableEntry>::const_iterator;
    
// //     // Initialize iterators for each memtable's snapshot secondary buffer
// //     std::vector<BtreeIterator> iterators;
// //     std::vector<BtreeIterator> end_iterators;
    
// //     for (const Memtable* memtable : memtables) {
// //         const auto& btree = memtable->GetSnapshotSecondaryBuffer();
// //         iterators.push_back(btree.begin());
// //         end_iterators.push_back(btree.end());
// //     }

// //     std::vector<uint8_t> output_buffer = std::vector<uint8_t>(4096 * pages_before_flush);
// //     size_t output_chunks = 0;

// //     std::vector<uint8_t> output_valid_pages;
// //     std::vector<uint8_t> output_prefix_lengths;

// //     std::vector<uint8_t> ovp_acc;
// //     ovp_acc.push_back(0);
// //     std::vector<uint8_t> opl_acc;
// //     opl_acc.push_back(0);

// //     size_t write_pos = 2;
// //     std::vector<uint8_t> kv_buf_res;
// //     kv_buf_res.reserve(4094); // Page size - 2 bytes for offset/header

// //     int last_page_with_key = -1;
// //     bool is_new_page = true;
// //     uint64_t pages_written = 0;
// //     bool has_key = false;


// //     std::vector<uint8_t> last_prefix;
// //     std::vector<uint8_t> last_key;
    
// //     // K-way merge loop
// //     while (true) {
// //         // Find the minimum key among all current iterator positions
// //         int min_idx = -1;
// //         for (size_t i = 0; i < iterators.size(); ++i) {
// //             if (iterators[i] == end_iterators[i]) {
// //                 continue; // Skip exhausted iterators
// //             }
            
// //             if (min_idx == -1) {
// //                 min_idx = static_cast<int>(i);
// //             } else {
// //                 // Lexicographic comparison: find minimum key
// //                 if (iterators[i]->first < iterators[min_idx]->first) {
// //                     min_idx = static_cast<int>(i);
// //                 }
// //             }
// //         }
        
// //         // All iterators exhausted
// //         if (min_idx == -1) {
// //             break;
// //         }
        
// //         // Get the minimum key
// //         const std::vector<uint8_t>& min_key = iterators[min_idx]->first;
        
// //         // Resolve duplicates: find all iterators with the same key
// //         // and select the one with the highest sequence number
// //         int winner_idx = min_idx;
// //         uint64_t winner_seq = iterators[min_idx]->second.sequence_number;
        
// //         for (size_t i = 0; i < iterators.size(); ++i) {
// //             if (iterators[i] == end_iterators[i]) {
// //                 continue;
// //             }
            
// //             if (iterators[i]->first == min_key) {
// //                 // Same key found - compare sequence numbers
// //                 if (iterators[i]->second.sequence_number > winner_seq) {
// //                     winner_idx = static_cast<int>(i);
// //                     winner_seq = iterators[i]->second.sequence_number;
// //                 }
// //             }
// //         }
        
// //         // Extract the winning key and value
// //         const std::vector<uint8_t>& key = iterators[winner_idx]->first;
// //         const std::vector<uint8_t>& value = iterators[winner_idx]->second.value;
        
// //         // TODO: Use key and value for page construction
// //         size_t key_varint_size = VarintSize(key.size());
// //         size_t value_varint_size = VarintSize(value.size());
// //         size_t kv_size = key_varint_size + value_varint_size + key.size() + value.size();
// //         std::vector<uint8_t> kv_buf = kv_buf_res;
// //         if (key_varint_size + value_varint_size + key.size() + value.size() > 4094) {
// //             kv_buf = std::vector<uint8_t>(key_varint_size + value_varint_size + key.size() + value.size());
// //         }
// //         EncodeVarint(kv_buf.data(), key_varint_size, key.size());
// //         std::memcpy(kv_buf.data() + key_varint_size, key.data(), key.size());
// //         size_t bytes_after_key = key_varint_size + key.size();
// //         EncodeVarint(kv_buf.data() + bytes_after_key, value_varint_size, value.size());
// //         std::memcpy(kv_buf.data() + bytes_after_key + value_varint_size, value.data(), value.size());

// //         size_t bytes_written = 0;
// //         while (bytes_written < kv_size) {
// //             if (is_new_page) {
// //                 if (bytes_written == 0) {
// //                     output_valid_pages.push_back(1);
// //                     std::vector<uint8_t> prefix;
// //                     for (size_t i = 0; i < key.size() && i < 2; ++i) {
// //                         prefix.push_back(key[i]);
// //                     }
// //                     if (prefix == last_prefix && !last_key.empty()) {
// //                         // Find the first byte position where keys differ
// //                         size_t depth = 0;
// //                         size_t min_len = std::min(key.size(), last_key.size());
                        
// //                         // Find first differing byte
// //                         while (depth < min_len && key[depth] == last_key[depth]) {
// //                             depth++;
// //                         }
                        
// //                         // Depth is now the first position where keys differ (or min_len if equal up to that point)
// //                         // Since keys are sorted, if equal up to min_len, current key must be longer
// //                         // Differentiating byte is the byte at depth in the current key
// //                         uint8_t diff_byte = (depth < key.size()) ? key[depth] : 0;
                        
// //                         // TODO: Store depth and diff_byte for fence pointer metadata
// //                     }
// //                 }
// //                 is_new_page = false;
// //             }

// //             size_t rem_in_page = 4096 - (write_pos % 4096);
// //             size_t to_copy = std::min(rem_in_page, kv_size - bytes_written);
// //             std::memcpy(output_buffer.data() + write_pos, kv_buf.data() + bytes_written, to_copy);
// //             bytes_written += to_copy;
// //             write_pos += to_copy;
// //         }
        
// //         // Advance all iterators that had the winning key (skip duplicates)
// //         for (size_t i = 0; i < iterators.size(); ++i) {
// //             if (iterators[i] != end_iterators[i] && 
// //                 iterators[i]->first == min_key) {
// //                 ++iterators[i];
// //             }
// //         }
// //     }
// // }

// void FlushMemtables(const std::vector<Memtable*>& memtables,
//     const std::string& block_file_path,
//     const std::string& meta_file_path,
//     size_t pages_before_flush) {

//     if (memtables.empty()) {
//     return;
//     }

//     // Type alias for btree iterator
//     using BtreeIterator = absl::btree_map<std::vector<uint8_t>, MemtableEntry>::const_iterator;

//     // Initialize iterators for each memtable's snapshot secondary buffer
//     std::vector<BtreeIterator> iterators;
//     std::vector<BtreeIterator> end_iterators;

//     for (const Memtable* memtable : memtables) {
//         const auto& btree = memtable->GetSnapshotSecondaryBuffer();
//         iterators.push_back(btree.begin());
//         end_iterators.push_back(btree.end());
//     }

//     std::vector<uint8_t> output_buffer = std::vector<uint8_t>(4096 * pages_before_flush);
//     std::vector<std::vector<uint8_t>> output_keys;
//     std::vector<uint64_t> output_key_pages;

//     std::vector<uint8_t> output_valid_pages;
//     std::vector<uint8_t> output_prefix_lengths;

//     std::vector<uint8_t> ovp_acc;
//     ovp_acc.push_back(0);
//     std::vector<uint8_t> opl_acc;
//     opl_acc.push_back(0);

//     size_t write_pos = 2;
//     std::vector<uint8_t> kv_buf_res;
//     kv_buf_res.reserve(4094); // Page size - 2 bytes for offset/header

//     int last_page_with_key = -1;
//     bool is_new_page = true;
//     uint64_t pages_written = 0;
//     bool has_key = false;

//     std::vector<uint8_t> last_prefix;
//     std::vector<uint8_t> last_key;

//     // K-way merge loop
//     while (true) {
//         // Find the minimum key among all current iterator positions
//         int min_idx = -1;
//         for (size_t i = 0; i < iterators.size(); ++i) {
//             if (iterators[i] == end_iterators[i]) {
//                 continue; // Skip exhausted iterators
//             }

//             if (min_idx == -1) {
//                 min_idx = static_cast<int>(i);
//             } else {
//                 // Lexicographic comparison: find minimum key
//                 if (iterators[i]->first < iterators[min_idx]->first) {
//                     min_idx = static_cast<int>(i);
//                 }
//             }
//         }

//         // All iterators exhausted
//         if (min_idx == -1) {
//             break;
//         }

//         // Get the minimum key
//         const std::vector<uint8_t>& min_key = iterators[min_idx]->first;

//         // Resolve duplicates: find all iterators with the same key
//         // and select the one with the highest sequence number
//         int winner_idx = min_idx;
//         uint64_t winner_seq = iterators[min_idx]->second.sequence_number;

//         for (size_t i = 0; i < iterators.size(); ++i) {
//             if (iterators[i] == end_iterators[i]) {
//                 continue;
//             }

//             if (iterators[i]->first == min_key) {
//                 // Same key found - compare sequence numbers
//                 if (iterators[i]->second.sequence_number > winner_seq) {
//                     winner_idx = static_cast<int>(i);
//                     winner_seq = iterators[i]->second.sequence_number;
//                 }
//             }
//         }

//         // Extract the winning key and value
//         const std::vector<uint8_t>& key = iterators[winner_idx]->first;
//         const std::vector<uint8_t>& value = iterators[winner_idx]->second.value;

//         // TODO: Use key and value for page construction
//         size_t key_varint_size = VarintSize(key.size());
//         size_t value_varint_size = VarintSize(value.size());
//         size_t kv_size = key_varint_size + value_varint_size + key.size() + value.size();
//         std::vector<uint8_t> kv_buf = kv_buf_res;
//         if (key_varint_size + value_varint_size + key.size() + value.size() > 4094) {
//             kv_buf = std::vector<uint8_t>(key_varint_size + value_varint_size + key.size() + value.size());
//         }
//         EncodeVarint(kv_buf.data(), key_varint_size, key.size());
//         std::memcpy(kv_buf.data() + key_varint_size, key.data(), key.size());
//         size_t bytes_after_key = key_varint_size + key.size();
//         EncodeVarint(kv_buf.data() + bytes_after_key, value_varint_size, value.size());
//         std::memcpy(kv_buf.data() + bytes_after_key + value_varint_size, value.data(), value.size());

//         output_keys.push_back(key);
//         output_key_pages.push_back(write_pos/4096);

//         size_t bytes_written = 0;
//         while (bytes_written < kv_size) {
//             size_t rem_in_page = 4096 - (write_pos % 4096);
//             size_t to_copy = std::min(rem_in_page, kv_size - bytes_written);
//             std::memcpy(output_buffer.data() + write_pos, kv_buf.data() + bytes_written, to_copy);
//             bytes_written += to_copy;
//             write_pos += to_copy;
//             write_pos += 2*(bytes_written%4096 == 0);
            
//             if (write_pos/4096 > pages_before_flush) {
//                 WriteOutPages(output_buffer, output_keys, output_key_pages, block_file_path, meta_file_path, pages_written, &ovp_acc, &opl_acc);
//             }
//         }

//         // Advance all iterators that had the winning key (skip duplicates)
//         for (size_t i = 0; i < iterators.size(); ++i) {
//             if (iterators[i] != end_iterators[i] && iterators[i]->first == min_key) {
//                 ++iterators[i];
//             }
//         }
//     }
// }

// void WriteOutPages(const std::vector<uint8_t>& output_buffer,
//     const std::vector<std::vector<uint8_t>>& output_keys,
//     const std::vector<uint64_t>& output_key_pages,
//     const std::string& block_file_path,
//     const std::string& meta_file_path,
//     size_t pages_already_written,
//     std::vector<uint8_t>* ovp_acc,
//     std::vector<uint8_t>* opl_acc) {

    
// }

// } // namespace axiom

