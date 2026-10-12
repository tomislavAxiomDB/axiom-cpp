#pragma once

#include "axiom/slice.h"
#include "axiom/status.h"
#include <cstdint>
#include <vector>

namespace axiom {
class CompactionFilter {
public:
    enum class Decision { kKeep, kRemove, kChangeValue };
    struct Context { uint64_t sequence; bool bottommost; };
    virtual ~CompactionFilter() = default;
    virtual const char* Name() const = 0;
    // Called on complete values only, never an unresolved merge operand.
    // Implementations must be thread safe and must not re-enter the database.
    virtual Status Filter(const Context& context, Slice key, Slice value,
                          Decision* decision, std::vector<uint8_t>* replacement) const = 0;
};
} // namespace axiom
