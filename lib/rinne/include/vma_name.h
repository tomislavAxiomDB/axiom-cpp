#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <pthread.h>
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

// Name the mapping backing the calling pthread's usable stack.  glibc caches
// exited-thread stacks, so the label also makes cached stack residency
// distinguishable from allocator arenas after the thread exits.
inline void NameCurrentThreadStack(
    const char* name = "axiom-thread-stack") noexcept {
#if defined(__linux__)
    // pthread_getattr_np() may return a range that includes a PROT_NONE guard;
    // PR_SET_VMA_ANON_NAME rejects ranges spanning unlike VMAs.  Resolve the
    // one mapping containing this frame instead.  The frame address, not a
    // local's address: AddressSanitizer's use-after-return mode moves
    // addressable locals to a separate fake-stack mapping.
    const auto target = reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
    std::FILE* maps = std::fopen("/proc/self/maps", "re");
    if (maps == nullptr) return;
    char line[512];
    while (std::fgets(line, sizeof(line), maps) != nullptr) {
        unsigned long long start = 0;
        unsigned long long end = 0;
        char permissions[5]{};
        if (std::sscanf(line, "%llx-%llx %4s", &start, &end, permissions) != 3)
            continue;
        if (target < start || target >= end) continue;
        NameAnonymousVma(reinterpret_cast<void*>(
                             static_cast<std::uintptr_t>(start)),
                         static_cast<std::size_t>(end - start), name);
        break;
    }
    std::fclose(maps);
#else
    (void)name;
#endif
}
