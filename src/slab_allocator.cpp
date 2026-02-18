#include "slab_allocator.h"

namespace axiom {

Slab::Slab(size_t elementSize) {
    // TODO
}

Slab::~Slab() {
    // TODO
}

uint8_t* Slab::Allocate() {
    // TODO
    return nullptr;
}

void Slab::Free(uint8_t* ptr) {
    // TODO
}

uint8_t* Slab::Reallocate(uint8_t* oldPtr, size_t newSize) {
    // TODO
    return nullptr;
}

SlabAllocator::SlabAllocator() {
    // TODO
}

SlabAllocator::~SlabAllocator() {
    // TODO
}

uint8_t* SlabAllocator::Allocate(size_t size) {
    // TODO
    return nullptr;
}

uint8_t* SlabAllocator::Reallocate(uint8_t* ptr, size_t oldSize, size_t newSize) {
    // TODO
    return nullptr;
}

void SlabAllocator::Free(uint8_t* ptr, size_t size) {
    // TODO
}

uint8_t* SlabAllocator::ResolveForwardingPointer(uint8_t* ptr) {
    // TODO
    return ptr;
}

} // namespace axiom
