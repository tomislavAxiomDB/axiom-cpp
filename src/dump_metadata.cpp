#include "dump_metadata.h"
#include "storage_io.h"
#include <fstream>
#include <iomanip>
#include <iostream>
#include <vector>
#include <cstdint>

namespace axiom {

void DumpBMeta(const std::string& file_path) {
    axiom::storage::ifstream file(file_path, std::ios::binary);
    if (!file.is_open()) {
        std::cerr << "Error: Could not open file: " << file_path << std::endl;
        return;
    }

    // Get file size
    file.seekg(0, std::ios::end);
    size_t file_size = file.tellg();
    file.seekg(0, std::ios::beg);

    if (file_size == 0) {
        std::cout << "File is empty: " << file_path << std::endl;
        return;
    }

    // Each entry is 6 bytes
    size_t num_entries = file_size / 6;
    if (file_size % 6 != 0) {
        std::cerr << "Warning: File size (" << file_size << ") is not a multiple of 6 bytes" << std::endl;
    }

    std::cout << "=== BMeta File: " << file_path << " ===" << std::endl;
    std::cout << "File size: " << file_size << " bytes" << std::endl;
    std::cout << "Number of entries: " << num_entries << " (6 bytes per entry)" << std::endl;
    std::cout << std::endl;

    std::vector<uint8_t> buffer(6);
    for (size_t i = 0; i < num_entries; ++i) {
        file.read(reinterpret_cast<char*>(buffer.data()), 6);
        if (file.gcount() != 6) {
            std::cerr << "Error: Could not read complete entry at index " << i << std::endl;
            break;
        }

        uint8_t prefix0 = buffer[0];
        uint8_t prefix1 = buffer[1];
        uint32_t diff_depth = (static_cast<uint32_t>(buffer[2]) << 16) |
                              (static_cast<uint32_t>(buffer[3]) << 8) |
                              static_cast<uint32_t>(buffer[4]);
        uint8_t differentiator = buffer[5];

        std::cout << "Page " << std::setw(6) << i << ": ";
        std::cout << "prefix=[0x" << std::hex << std::setfill('0') << std::setw(2) 
                  << static_cast<int>(prefix0) << ", 0x" << std::setw(2) 
                  << static_cast<int>(prefix1) << std::dec << "]";
        std::cout << ", diff_depth=" << diff_depth;
        std::cout << ", differentiator=0x" << std::hex << std::setfill('0') << std::setw(2) 
                  << static_cast<int>(differentiator) << std::dec;
        std::cout << " ('";
        if (differentiator >= 32 && differentiator < 127) {
            std::cout << static_cast<char>(differentiator);
        } else {
            std::cout << ".";
        }
        std::cout << "')" << std::endl;
    }

    file.close();
}

void DumpVPMeta(const std::string& file_path) {
    axiom::storage::ifstream file(file_path, std::ios::binary);
    if (!file.is_open()) {
        std::cerr << "Error: Could not open file: " << file_path << std::endl;
        return;
    }

    // Get file size
    file.seekg(0, std::ios::end);
    size_t file_size = file.tellg();
    file.seekg(0, std::ios::beg);

    if (file_size == 0) {
        std::cout << "File is empty: " << file_path << std::endl;
        return;
    }

    // Each byte represents 8 pages
    size_t num_pages = file_size * 8;

    std::cout << "=== VPMeta File: " << file_path << " ===" << std::endl;
    std::cout << "File size: " << file_size << " bytes" << std::endl;
    std::cout << "Number of pages: " << num_pages << " (1 bit per page, 8 pages per byte)" << std::endl;
    std::cout << std::endl;

    std::vector<uint8_t> buffer(file_size);
    file.read(reinterpret_cast<char*>(buffer.data()), file_size);
    if (static_cast<size_t>(file.gcount()) != file_size) {
        std::cerr << "Error: Could not read complete file" << std::endl;
        file.close();
        return;
    }

    // Count valid pages
    size_t valid_count = 0;
    for (size_t byte_idx = 0; byte_idx < file_size; ++byte_idx) {
        uint8_t byte = buffer[byte_idx];
        for (int bit = 0; bit < 8; ++bit) {
            size_t page_idx = byte_idx * 8 + bit;
            if (page_idx >= num_pages) break;
            if (byte & (1 << bit)) {
                valid_count++;
            }
        }
    }

    std::cout << "Valid pages: " << valid_count << " / " << num_pages << std::endl;
    std::cout << std::endl;

    // Print first 100 pages in detail, then summary
    size_t pages_to_print = std::min(num_pages, static_cast<size_t>(100));
    std::cout << "First " << pages_to_print << " pages:" << std::endl;
    for (size_t page_idx = 0; page_idx < pages_to_print; ++page_idx) {
        size_t byte_idx = page_idx / 8;
        int bit = page_idx % 8;
        bool is_valid = (buffer[byte_idx] & (1 << bit)) != 0;
        
        if (page_idx % 16 == 0) {
            std::cout << std::endl << "Pages " << std::setw(6) << page_idx << "-" 
                      << std::setw(6) << (page_idx + 15) << ": ";
        }
        std::cout << (is_valid ? "1" : "0");
    }
    std::cout << std::endl;

    if (num_pages > pages_to_print) {
        std::cout << std::endl << "... (showing first " << pages_to_print << " of " << num_pages << " pages)" << std::endl;
    }

    file.close();
}

void DumpPLMeta(const std::string& file_path) {
    axiom::storage::ifstream file(file_path, std::ios::binary);
    if (!file.is_open()) {
        std::cerr << "Error: Could not open file: " << file_path << std::endl;
        return;
    }

    // Get file size
    file.seekg(0, std::ios::end);
    size_t file_size = file.tellg();
    file.seekg(0, std::ios::beg);

    if (file_size == 0) {
        std::cout << "File is empty: " << file_path << std::endl;
        return;
    }

    // Each 8 pages requires 2 bytes (pl_v1 and pl_v2)
    // pl_v1: pages 0-3 (2 bits each)
    // pl_v2: pages 4-7 (2 bits each)
    size_t num_byte_pairs = file_size / 2;
    if (file_size % 2 != 0) {
        std::cerr << "Warning: File size (" << file_size << ") is not a multiple of 2 bytes" << std::endl;
    }
    size_t num_pages = num_byte_pairs * 8;

    std::cout << "=== PLMeta File: " << file_path << " ===" << std::endl;
    std::cout << "File size: " << file_size << " bytes" << std::endl;
    std::cout << "Number of pages: " << num_pages << " (2 bits per page, 2 bytes per 8 pages)" << std::endl;
    std::cout << std::endl;

    std::vector<uint8_t> buffer(file_size);
    file.read(reinterpret_cast<char*>(buffer.data()), file_size);
    if (static_cast<size_t>(file.gcount()) != file_size) {
        std::cerr << "Error: Could not read complete file" << std::endl;
        file.close();
        return;
    }

    // Print first 100 pages in detail
    size_t pages_to_print = std::min(num_pages, static_cast<size_t>(100));
    std::cout << "First " << pages_to_print << " pages:" << std::endl;
    for (size_t page_idx = 0; page_idx < pages_to_print; ++page_idx) {
        size_t pair_idx = page_idx / 8;
        size_t page_in_pair = page_idx % 8;
        
        if (pair_idx >= num_byte_pairs) break;
        
        uint8_t pl_v1 = buffer[pair_idx * 2];
        uint8_t pl_v2 = buffer[pair_idx * 2 + 1];
        
        uint8_t prefix_length;
        if (page_in_pair < 4) {
            // Extract from pl_v1
            int shift = (page_in_pair % 4) * 2;
            prefix_length = (pl_v1 >> shift) & 0x03;
        } else {
            // Extract from pl_v2
            int shift = (page_in_pair % 4) * 2;
            prefix_length = (pl_v2 >> shift) & 0x03;
        }
        
        if (page_idx % 16 == 0) {
            std::cout << std::endl << "Pages " << std::setw(6) << page_idx << "-" 
                      << std::setw(6) << (page_idx + 15) << ": ";
        }
        std::cout << static_cast<int>(prefix_length);
        if (page_idx < pages_to_print - 1 && (page_idx + 1) % 16 != 0) {
            std::cout << " ";
        }
    }
    std::cout << std::endl;

    if (num_pages > pages_to_print) {
        std::cout << std::endl << "... (showing first " << pages_to_print << " of " << num_pages << " pages)" << std::endl;
    }

    file.close();
}

} // namespace axiom
