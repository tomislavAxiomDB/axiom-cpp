#pragma once

#include "record_format.h"

namespace axiom {

constexpr uint16_t kRecordPageBytes = 4096;
constexpr uint16_t kRecordPageContinuesGroup = 0x8000;
// Page layout is independent of the record codec. Metadata versions <= 7
// imply layout 1; new writers always use layout 2 and XXH3's low 32 bits.
constexpr uint32_t kLegacyPageFormat = 1;
constexpr uint32_t kChecksummedPageFormat = 2;
constexpr uint32_t kNoPageChecksum = 0;
constexpr uint32_t kXxh3PageChecksum = 1;
constexpr uint16_t kChecksummedPageEnd = kRecordPageBytes - 4;
constexpr uint16_t kChecksummedPagePayload = kChecksummedPageEnd - 2;

constexpr bool ValidRecordPageFormat(uint32_t format, uint32_t checksum) {
    return (format == kLegacyPageFormat && checksum == kNoPageChecksum) ||
           (format == kChecksummedPageFormat && checksum == kXxh3PageChecksum);
}
constexpr uint16_t RecordPageEnd(uint32_t format) {
    return format == kChecksummedPageFormat ? kChecksummedPageEnd : kRecordPageBytes;
}
// Keep both divisors constant so per-record coordinate arithmetic retains
// compiler strength reduction when mixed page layouts are present.
inline size_t RecordPageIndex(size_t logical, uint32_t format) {
    return format == kChecksummedPageFormat ? logical / kChecksummedPagePayload
                                           : logical / (kRecordPageBytes - 2);
}
inline size_t RecordPagePosition(size_t logical, uint32_t format) {
    return format == kChecksummedPageFormat ? logical % kChecksummedPagePayload
                                           : logical % (kRecordPageBytes - 2);
}

// The writer's existing zeroed buffers supply deterministic tail padding.
// Finalize exactly once after the last payload/header write, before handing
// the page to asynchronous I/O. Verification precedes decode/cache admission;
// immutable cache hits need no checksum work or extra cache state.
void FinalizeRecordPage(uint8_t* page);
bool VerifyRecordPage(const void* page, uint32_t format);

// Zero marks a page containing only a previous record's continuation. A typed
// record-start page may additionally say its first key continues the previous
// valid page's version group. Other high bits and offset one are corruption.
inline uint16_t RecordPageOffset(const uint8_t* page, uint32_t format) {
    const uint16_t header = static_cast<uint16_t>(uint16_t{page[0]} << 8 | page[1]);
    const uint16_t allowed = format == kTypedRecordFormat ? 0x8fff : 0x0fff;
    if (header & ~allowed) return kRecordPageBytes;
    const uint16_t offset = header & 0x0fff;
    if (offset == 1 || (offset == 0 && header != 0)) return kRecordPageBytes;
    return offset;
}
inline bool RecordPageContinuesGroup(const uint8_t* page, uint32_t format) {
    return format == kTypedRecordFormat && (page[0] & 0x80) != 0;
}
inline void WriteRecordPageHeader(uint8_t* page, uint16_t offset, bool continues_group) {
    const uint16_t header = offset | (continues_group ? kRecordPageContinuesGroup : 0);
    page[0] = static_cast<uint8_t>(header >> 8);
    page[1] = static_cast<uint8_t>(header);
}

} // namespace axiom
