#pragma once

#include "record_page.h"
#include "storage_io.h"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <string>

// Metadata-only fixtures still need real page-aligned SST extents. Empty
// legacy pages use a legal first-record offset and zero-tail sentinel; use
// storage streams so the same fixture works in directory and pool backends.
inline void WriteMetadataFixtureSst(const std::string& path, size_t pages) {
    std::array<char, 16 * axiom::kRecordPageBytes> block{};
    for (size_t page = 0; page != 16; ++page)
        block[page * axiom::kRecordPageBytes + 1] = 2;
    axiom::storage::ofstream output(path, std::ios::binary | std::ios::trunc);
    while (pages != 0 && output) {
        const size_t count = std::min(pages, size_t{16});
        output.write(block.data(), static_cast<std::streamsize>(count * axiom::kRecordPageBytes));
        pages -= count;
    }
    output.close();
    if (!output) throw std::runtime_error("cannot write metadata fixture SST: " + path);
}
