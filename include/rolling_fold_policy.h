#pragma once

#include <cstdint>

namespace axiom {
// Payload work, not sparse virtual SST extents or nominal level capacity.
// Division avoids overflow at the uint64 boundary. Tiny feeders cannot
// repeatedly rewrite a large resident; a fold grows it by >=5x before dedup.
inline constexpr bool ShouldFoldOversizedIncoming(uint64_t incoming_pages,
                                                  uint64_t resident_pages) {
    return resident_pages != 0 && incoming_pages / 4u >= resident_pages;
}
} // namespace axiom
