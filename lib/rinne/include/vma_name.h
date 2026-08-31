#pragma once

#include <cstddef>
#include <cstdint>
#include <sys/prctl.h>
#include <unistd.h>

#ifndef PR_SET_VMA
#define PR_SET_VMA 0x53564d41
#endif

#ifndef PR_SET_VMA_ANON_NAME
#define PR_SET_VMA_ANON_NAME 0
#endif

// Give Linux anonymous VMAs stable ownership labels in /proc/<pid>/smaps.
// This is diagnostic metadata only: failure leaves the mapping usable and is
// intentionally ignored so older kernels retain identical allocator behavior.
inline void NameAnonymousVma(void* address, std::size_t bytes,
                             const char* name) noexcept {
    if (address == nullptr || bytes == 0 || name == nullptr) return;
    const long raw_page = ::sysconf(_SC_PAGESIZE);
    const std::size_t page = raw_page > 0
        ? static_cast<std::size_t>(raw_page) : std::size_t{4096};
    if (bytes > static_cast<std::size_t>(-1) - (page - 1)) return;
    const std::size_t rounded = (bytes + page - 1) & ~(page - 1);
    (void)::prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME,
                  reinterpret_cast<std::uintptr_t>(address), rounded, name);
}
