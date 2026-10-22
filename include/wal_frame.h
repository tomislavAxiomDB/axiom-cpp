#pragma once

#include "axiom/write_batch.h"
#include <array>
#include <functional>
#include <string>

namespace axiom::wal_frame {

// Version 3. A sync boundary ends on a device page. Later appends never
// overwrite a page containing an acknowledged transaction. Frame checksums
// cover both the sequence/length and the complete ordered write program.
constexpr size_t kPage = 4096;
constexpr size_t kHeader = 32;
constexpr size_t kTrailer = 8;
constexpr uint64_t kFileMagic = 0x034c41574d4f4958ull;
constexpr uint64_t kBatchMagic = 0x0348435441425841ull;
constexpr uint64_t kPointMagic = 0x03544e494f505841ull;
uint64_t Load64(const uint8_t* bytes);
void Store64(uint8_t* bytes, uint64_t value);
uint64_t Checksum(const void* bytes, size_t size);
std::array<uint8_t, kHeader> Header(uint64_t kind, size_t bytes, uint64_t first);
bool IsFramed(const std::string& path);

struct Result {
    uint64_t first = UINT64_MAX, last = 0, frames = 0;
    bool incomplete_tail = false;
};
// Bounded by the configured maximum write image, never an on-disk length alone.
// All complete frames are checked before invoking the callback. A physically
// incomplete final frame is ignored; checksum/encoding corruption is an error.
Result Read(const std::string& path, size_t maximum_payload,
            const std::function<void(uint64_t, const WriteBatch&)>& apply = {});

} // namespace axiom::wal_frame
