#include "record_page.h"
#define XXH_INLINE_ALL
#include <xxhash.h>

namespace axiom {
namespace {
uint32_t Checksum(const void* page) {
    return static_cast<uint32_t>(XXH3_64bits(page, kChecksummedPageEnd));
}
}

void FinalizeRecordPage(uint8_t* page) {
    const uint32_t checksum = Checksum(page);
    // Canonical little-endian trailer, independent of host byte order.
    for (unsigned i = 0; i < 4; ++i)
        page[kChecksummedPageEnd + i] = static_cast<uint8_t>(checksum >> (8 * i));
}

bool VerifyRecordPage(const void* bytes, uint32_t format) {
    if (format == kLegacyPageFormat) return true;
    if (format != kChecksummedPageFormat) return false;
    const auto* page = static_cast<const uint8_t*>(bytes);
    uint32_t stored = 0;
    for (unsigned i = 0; i < 4; ++i)
        stored |= uint32_t{page[kChecksummedPageEnd + i]} << (8 * i);
    return stored == Checksum(page);
}
} // namespace axiom
