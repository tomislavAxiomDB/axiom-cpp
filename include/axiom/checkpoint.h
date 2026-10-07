#pragma once
#include "axiom/status.h"
#include <cstdint>
#include <string>

namespace axiom {
struct CheckpointInfo {
    uint64_t files = 0, linked_files = 0, copied_bytes = 0;
};
class Checkpoint {
public:
    // Verify a sealed checkpoint before opening it for new writes.
    static Status Verify(const std::string& directory);
};
}
