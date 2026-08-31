#ifndef AXIOM_MMAP_LARGE_ALLOCATOR_H
#define AXIOM_MMAP_LARGE_ALLOCATOR_H

#include <cstddef>
#include <cstring>
#include <cstdlib>
#include <limits>
#include <new>
#include <sys/mman.h>
#include <type_traits>
#include <vector>

#include "vma_name.h"

namespace axiom {

// Allocator for explicitly selected, single-owner arrays with phase-bounded
// lifetimes.  Large blocks bypass ptmalloc's arenas so destruction returns
// their pages to the kernel deterministically; small blocks use malloc to
// avoid mmap syscall overhead.  This is intentionally opt-in rather than a
// process-wide allocator replacement.
template <typename T>
class MmapLargeAllocator {
public:
    using value_type = T;
    using is_always_equal = std::false_type;
    using propagate_on_container_move_assignment = std::true_type;
    using propagate_on_container_swap = std::true_type;

    MmapLargeAllocator() noexcept = default;
    explicit MmapLargeAllocator(const char* vma_name) noexcept
        : vma_name_(vma_name != nullptr ? vma_name : kDefaultVmaName) {}
    template <typename U>
    MmapLargeAllocator(const MmapLargeAllocator<U>& other) noexcept
        : vma_name_(other.vma_name()) {}

    [[nodiscard]] const char* vma_name() const noexcept { return vma_name_; }

    [[nodiscard]] T* allocate(size_t n) {
        if (n > std::numeric_limits<size_t>::max() / sizeof(T))
            throw std::bad_array_new_length();
        const size_t bytes = n * sizeof(T);
        if (bytes < kMmapThreshold) {
            void* p = std::malloc(bytes);
            if (p == nullptr && bytes != 0) throw std::bad_alloc();
            return static_cast<T*>(p);
        }
        void* p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) throw std::bad_alloc();
        NameAnonymousVma(p, bytes, vma_name_);
        return static_cast<T*>(p);
    }

    void deallocate(T* p, size_t n) noexcept {
        if (p == nullptr) return;
        const size_t bytes = n * sizeof(T);
        if (bytes < kMmapThreshold)
            std::free(p);
        else
            (void)::munmap(p, bytes);
    }

private:
    static constexpr const char* kDefaultVmaName = "axiom-mmap-large";
    static constexpr size_t kMmapThreshold = 64u * 1024u;
    const char* vma_name_ = kDefaultVmaName;
};

template <typename T, typename U>
bool operator==(const MmapLargeAllocator<T>& lhs,
                const MmapLargeAllocator<U>& rhs) noexcept {
    return std::strcmp(lhs.vma_name(), rhs.vma_name()) == 0;
}
template <typename T, typename U>
bool operator!=(const MmapLargeAllocator<T>& lhs,
                const MmapLargeAllocator<U>& rhs) noexcept {
    return !(lhs == rhs);
}

template <typename T>
using MmapLargeVector = std::vector<T, MmapLargeAllocator<T>>;

}  // namespace axiom

#endif  // AXIOM_MMAP_LARGE_ALLOCATOR_H
