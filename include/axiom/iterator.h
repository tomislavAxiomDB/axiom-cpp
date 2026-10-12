#pragma once

#include "axiom/slice.h"
#include "axiom/status.h"

namespace axiom {

// A consistent view fixed at creation. Bounds are owned by the iterator.
// Seek resets the prefix to its target when prefix_same_as_start is enabled;
// SeekToFirst/Last traverse all keys within the bounds. Next/Prev require Valid.
// key/value are borrowed until the next positioning operation. The Database
// must remain alive while positioning; destroying an iterator after it is safe.
class Iterator {
public:
    virtual ~Iterator() = default;
    virtual void Seek(Slice target) = 0;
    virtual void SeekForPrev(Slice target) = 0;
    virtual void SeekToFirst() = 0;
    virtual void SeekToLast() = 0;
    virtual void Next() = 0;
    virtual void Prev() = 0;
    virtual bool Valid() const = 0;
    virtual Slice key() const = 0;
    virtual Slice value() const = 0;
    virtual Status status() const = 0;
};

} // namespace axiom
