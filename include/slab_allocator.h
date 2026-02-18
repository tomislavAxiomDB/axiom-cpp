#ifndef SLAB_ALLOCATOR_H
#define SLAB_ALLOCATOR_H

#include <cstdint>

namespace axiom {

struct ForwardingPointer {
    // TODO
};

class Slab {
public:
    Slab(size_t elementSize);
    ~Slab();
    
    uint8_t* Allocate();
    void Free(uint8_t* ptr);
    uint8_t* Reallocate(uint8_t* oldPtr, size_t newSize);
    
private:
    size_t numElts_;
};

class SlabAllocator {
public:
    SlabAllocator();
    ~SlabAllocator();
    
    uint8_t* Allocate(size_t size);
    uint8_t* Reallocate(uint8_t* ptr, size_t oldSize, size_t newSize);
    void Free(uint8_t* ptr, size_t size);
    
    static uint8_t* ResolveForwardingPointer(uint8_t* ptr);
    
private:
    // TODO
};

} // namespace axiom

#endif // SLAB_ALLOCATOR_H
