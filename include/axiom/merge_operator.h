#pragma once

#include "axiom/slice.h"
#include "axiom/status.h"
#include <cstdint>
#include <vector>

namespace axiom {

// An associative operand composition. PartialMerge(older, newer) produces one
// operand equivalent to applying those two in that order; it need not commute.
// FullMerge applies that operand to an optional existing value. Both callbacks
// must be deterministic and safe to call concurrently. Name is a stable format
// identity: changing an operator's interpretation requires a different name.
class MergeOperator {
public:
    virtual ~MergeOperator() = default;
    virtual const char* Name() const = 0;
    virtual Status PartialMerge(Slice key, Slice older, Slice newer,
                                std::vector<uint8_t>* operand) const = 0;
    virtual Status FullMerge(Slice key, const Slice* existing, Slice operand,
                             std::vector<uint8_t>* value) const = 0;
};
} // namespace axiom
