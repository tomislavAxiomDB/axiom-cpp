#include "process_memory.h"
#include "vma_name.h"

#include <cstdint>
#include <atomic>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <fcntl.h>
#include <iostream>
#include <thread>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {

struct Mapping {
    explicit Mapping(size_t size, int fd = -1)
        : bytes(size), data(::mmap(nullptr, size, PROT_READ | PROT_WRITE,
              MAP_PRIVATE | (fd < 0 ? MAP_ANONYMOUS : 0), fd, 0)) {}
    ~Mapping() { if (data != MAP_FAILED) (void)::munmap(data, bytes); }
    Mapping(const Mapping&) = delete;
    Mapping& operator=(const Mapping&) = delete;
    size_t bytes;
    void* data;
};

bool ResidentLedger(const axiom::ProcessMemorySnapshot& snapshot) {
    return snapshot.valid && !snapshot.full_details_valid &&
        snapshot.resident_scan_calls != 0 &&
        snapshot.source == axiom::ProcessMemorySource::kPagemapScan &&
        std::strcmp(axiom::ProcessMemorySourceName(snapshot.source),
                    "pagemap-scan") == 0 &&
        snapshot.total.pss_kib == 0 && snapshot.total.private_clean_kib == 0 &&
        snapshot.total.private_dirty_kib == 0 && snapshot.total.shared_clean_kib == 0 &&
        snapshot.total.shared_dirty_kib == 0 &&
        snapshot.Classified().virtual_kib == snapshot.total.virtual_kib &&
        snapshot.Classified().rss_kib == snapshot.total.rss_kib &&
        snapshot.Classified().anonymous_kib == snapshot.total.anonymous_kib &&
        snapshot.Classified().swap_kib == snapshot.total.swap_kib;
}

bool CheckResidentSnapshots() {
#if defined(PAGEMAP_SCAN) && defined(PAGE_IS_PFNZERO)
    constexpr size_t page = 4096;
    // A >256 MiB VA span exercises bounded walks. More than 256 separated
    // populated runs exercise fixed-output-vector exhaustion and walk_end.
    constexpr size_t sparse_bytes = 512u << 20;
    Mapping sparse(sparse_bytes);
    Mapping zero(2u << 20);
    Mapping huge(4u << 20);
    if (sparse.data == MAP_FAILED || zero.data == MAP_FAILED ||
        huge.data == MAP_FAILED) return false;
    page_region region{};
    pm_scan_arg supported{};
    supported.size = sizeof(supported);
    supported.start = reinterpret_cast<uintptr_t>(sparse.data);
    supported.end = supported.start + page;
    supported.vec = reinterpret_cast<uintptr_t>(&region);
    supported.vec_len = 1;
    supported.category_mask = PAGE_IS_PRESENT;
    supported.return_mask = PAGE_IS_PRESENT;
    const int pmfd = ::open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
    if (pmfd < 0) return false;
    const int available = ::ioctl(pmfd, PAGEMAP_SCAN, &supported);
    const int saved_errno = errno;
    ::close(pmfd);
    if (available < 0 && (saved_errno == ENOTTY || saved_errno == EINVAL)) {
        std::cout << "SKIP resident-only ledger: kernel lacks PAGEMAP_SCAN\n";
        return true;
    }
    if (available < 0) return false;

    NameAnonymousVma(sparse.data, sparse.bytes, "rinne-megaslab");
    NameAnonymousVma(zero.data, zero.bytes, "rinne-slab-meta");
    NameAnonymousVma(huge.data, huge.bytes, "rinne-large-region");
    if (::madvise(sparse.data, sparse.bytes, MADV_NOHUGEPAGE) != 0)
        return false;
    auto* sparse_pages = static_cast<volatile uint8_t*>(sparse.data);
    for (size_t i = 0; i < 1024; i += 2) sparse_pages[i * page] = 1;
    sparse_pages[sparse.bytes - page] = 1;
    // Reading anonymous zeros creates present shared-zero PTEs but NO RSS.
    // Disable THP for this oracle so its exact 4 KiB residency is deterministic.
    if (::madvise(zero.data, zero.bytes, MADV_NOHUGEPAGE) != 0) return false;
    const auto* zero_pages = static_cast<volatile uint8_t*>(zero.data);
    uint8_t zeros = 0;
    for (size_t offset = 0; offset < zero.bytes; offset += page)
        zeros = static_cast<uint8_t>(zeros | zero_pages[offset]);
    if (zeros != 0) return false;

    constexpr uintptr_t huge_bytes = 2u << 20;
    const uintptr_t huge_start = (reinterpret_cast<uintptr_t>(huge.data) +
                                  huge_bytes - 1) & ~(huge_bytes - 1);
    void* const huge_span = reinterpret_cast<void*>(huge_start);
    if (::madvise(huge_span, huge_bytes, MADV_HUGEPAGE) != 0) return false;
    auto* huge_pages = static_cast<volatile uint8_t*>(huge_span);
    for (size_t offset = 0; offset < huge_bytes; offset += page)
        huge_pages[offset] = 1;
#ifdef MADV_COLLAPSE
    // Promotion is best effort: constrained/THP-disabled hosts still exercise
    // the same resident-byte oracle with ordinary PTEs rather than skipping it.
    (void)::madvise(huge_span, huge_bytes, MADV_COLLAPSE);
#endif

    const auto full = axiom::ReadProcessMemorySnapshot();
    const auto resident = axiom::ReadProcessMemoryResidentSnapshot();
    if (!full.valid || !full.full_details_valid || !ResidentLedger(resident) ||
        resident.rinne_megaslab.rss_kib != 513 * 4 ||
        resident.rinne_megaslab.rss_kib != full.rinne_megaslab.rss_kib ||
        resident.rinne_slab_meta.rss_kib != 0 || full.rinne_slab_meta.rss_kib != 0 ||
        resident.rinne_large_regions.rss_kib != 2048 ||
        resident.rinne_large_regions.rss_kib != full.rinne_large_regions.rss_kib ||
        resident.RinneTotal().rss_kib != full.RinneTotal().rss_kib) {
        std::cerr << "resident sparse/zero/THP oracle failed: valid=" << resident.valid
                  << " sparse=" << resident.rinne_megaslab.rss_kib
                  << " zero=" << resident.rinne_slab_meta.rss_kib
                  << " huge=" << resident.rinne_large_regions.rss_kib << '\n';
        return false;
    }
    if (::madvise(sparse.data, sparse.bytes, MADV_DONTNEED) != 0) return false;
    const auto discarded = axiom::ReadProcessMemoryResidentSnapshot();
    if (!ResidentLedger(discarded) || discarded.rinne_megaslab.rss_kib != 0)
        return false;

    // Private file COW must contribute anonymous RSS even though the VMA is
    // still classified file_backed by pathname. Compare only this stable
    // category, not process-wide RSS changed by the sampler's own stack/heap.
    std::FILE* file = std::tmpfile();
    if (file == nullptr) return false;
    struct CloseFile { std::FILE* file; ~CloseFile() { std::fclose(file); } } close{file};
    std::array<uint8_t, page * 2> file_bytes{};
    file_bytes.fill(0x5a);
    if (::pwrite(::fileno(file), file_bytes.data(), file_bytes.size(), 0) !=
        static_cast<ssize_t>(file_bytes.size())) return false;
    Mapping cow(file_bytes.size(), ::fileno(file));
    if (cow.data == MAP_FAILED) return false;
    auto* cow_pages = static_cast<volatile uint8_t*>(cow.data);
    if (cow_pages[0] != 0x5a) return false;
    cow_pages[page] = 0x7b;
    const auto cow_full = axiom::ReadProcessMemorySnapshot();
    const auto cow_resident = axiom::ReadProcessMemoryResidentSnapshot();
    if (!ResidentLedger(cow_resident) || !cow_full.valid ||
        cow_resident.file_backed.anonymous_kib != cow_full.file_backed.anonymous_kib ||
        cow_resident.file_backed.anonymous_kib < 4 ||
        cow_resident.file_backed.rss_kib < 8)
        return false;
    return true;
#else
    std::cout << "SKIP resident-only ledger: build headers lack PAGEMAP_SCAN\n";
    return true;
#endif
}

// AddressSanitizer's use-after-return checking gives instrumented frames'
// arrays a separate fake stack, so the pages written below would not land on
// the pthread stack being measured. This frame alone is left uninstrumented.
__attribute__((noinline, no_sanitize_address)) void TouchThreadStackPages() {
    volatile std::uint8_t pages[256 * 1024]{};
    for (std::size_t offset = 0; offset < sizeof(pages); offset += 4096)
        pages[offset] = 1;
}
}  // namespace

int main() {
    const std::filesystem::path synthetic_path =
        std::filesystem::temp_directory_path() /
        ("axiom-process-memory-" + std::to_string(::getpid()) + ".smaps");
    {
        std::ofstream out(synthetic_path);
        out << "100000000-108000000 rw-p 00000000 00:00 0\n"
            << "Size:             131072 kB\n"
            << "Rss:                1024 kB\n"
            << "Pss:                1024 kB\n"
            << "Anonymous:          1024 kB\n"
            << "Private_Dirty:      1024 kB\n"
            << "200000000-205000000 rw-p 00000000 00:00 0\n"
            << "Size:              81920 kB\n"
            << "Rss:                2048 kB\n"
            << "Pss:                2048 kB\n"
            << "Anonymous:          2048 kB\n"
            << "Private_Dirty:      2048 kB\n"
            << "205000000-208000000 ---p 00000000 00:00 0\n"
            << "Size:              49152 kB\n"
            << "Rss:                   0 kB\n"
            << "Pss:                   0 kB\n"
            << "Anonymous:             0 kB\n";
    }
    const auto synthetic =
        axiom::ReadProcessMemorySnapshotFile(synthetic_path.string());
    std::error_code remove_error;
    std::filesystem::remove(synthetic_path, remove_error);
    if (!synthetic.valid || !synthetic.full_details_valid ||
        synthetic.resident_scan_calls != 0 || synthetic.resident_scan_max_ns != 0 ||
        synthetic.source != axiom::ProcessMemorySource::kSmaps ||
        synthetic.glibc_nonmain_arenas.virtual_kib != 212992 ||
        synthetic.glibc_nonmain_arenas.rss_kib != 3072 ||
        synthetic.glibc_nonmain_arena_reservations.virtual_kib != 49152 ||
        synthetic.Classified().virtual_kib != synthetic.total.virtual_kib ||
        synthetic.Classified().rss_kib != synthetic.total.rss_kib) {
        std::cerr << "merged glibc arena geometry was not classified: arena_va="
                  << synthetic.glibc_nonmain_arenas.virtual_kib
                  << " arena_rss="
                  << synthetic.glibc_nonmain_arenas.rss_kib
                  << " reservation_va="
                  << synthetic.glibc_nonmain_arena_reservations.virtual_kib
                  << '\n';
        return 1;
    }

    const auto before = axiom::ReadProcessMemorySnapshot();
    if (!before.valid ||
        before.Classified().rss_kib != before.total.rss_kib ||
        before.Classified().virtual_kib != before.total.virtual_kib) {
        std::cerr << "initial smaps ledger is incomplete\n";
        return 1;
    }
    if (before.glibc_counters_valid &&
        (before.glibc_arena_bytes !=
             before.glibc_inuse_bytes + before.glibc_free_bytes ||
         !before.glibc_arena_vma_exact)) {
        std::cerr << "glibc arena counters do not reconcile: arena="
                  << before.glibc_arena_bytes
                  << " inuse=" << before.glibc_inuse_bytes
                  << " free=" << before.glibc_free_bytes
                  << " vma_gap=" << before.glibc_arena_vma_gap_bytes << '\n';
        return 1;
    }

    std::atomic<bool> stack_ready{false};
    std::atomic<bool> stack_stop{false};
    std::thread named_stack([&] {
        NameCurrentThreadStack();
        TouchThreadStackPages();
        stack_ready.store(true, std::memory_order_release);
        while (!stack_stop.load(std::memory_order_acquire))
            std::this_thread::yield();
    });
    while (!stack_ready.load(std::memory_order_acquire))
        std::this_thread::yield();
    const auto with_named_stack = axiom::ReadProcessMemorySnapshot();
    stack_stop.store(true, std::memory_order_release);
    named_stack.join();
    if (with_named_stack.thread_stacks.vmas <= before.thread_stacks.vmas ||
        with_named_stack.thread_stacks.rss_kib <
            before.thread_stacks.rss_kib + 128) {
        std::cerr << "named pthread stack was not attributed: before_vmas="
                  << before.thread_stacks.vmas << " after_vmas="
                  << with_named_stack.thread_stacks.vmas
                  << " before_rss_kib=" << before.thread_stacks.rss_kib
                  << " after_rss_kib="
                  << with_named_stack.thread_stacks.rss_kib << '\n';
        return 1;
    }

    constexpr std::size_t bytes = 2u << 20;
    void* mapping = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED) {
        std::cerr << "test mmap failed\n";
        return 1;
    }
    NameAnonymousVma(mapping, bytes, "axiom-reader-buffer");
    auto* pages = static_cast<volatile std::uint8_t*>(mapping);
    for (std::size_t offset = 0; offset < bytes; offset += 4096)
        pages[offset] = 1;

    const auto after = axiom::ReadProcessMemorySnapshot();
    const uint64_t reader_growth =
        after.axiom_reader_buffers.rss_kib >=
                before.axiom_reader_buffers.rss_kib
            ? after.axiom_reader_buffers.rss_kib -
                  before.axiom_reader_buffers.rss_kib
            : 0;
    ::munmap(mapping, bytes);

    void* route_scratch_mapping = ::mmap(
        nullptr, bytes, PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (route_scratch_mapping == MAP_FAILED) {
        std::cerr << "route scratch test mmap failed\n";
        return 1;
    }
    NameAnonymousVma(route_scratch_mapping, bytes, "axiom-route-scratch");
    auto* route_scratch_pages =
        static_cast<volatile std::uint8_t*>(route_scratch_mapping);
    for (std::size_t offset = 0; offset < bytes; offset += 4096)
        route_scratch_pages[offset] = 1;
    const auto with_route_scratch = axiom::ReadProcessMemorySnapshot();
    const uint64_t route_scratch_growth =
        with_route_scratch.axiom_route_scratch.rss_kib >=
                before.axiom_route_scratch.rss_kib
            ? with_route_scratch.axiom_route_scratch.rss_kib -
                  before.axiom_route_scratch.rss_kib
            : 0;
    ::munmap(route_scratch_mapping, bytes);

    void* topology_mapping = ::mmap(
        nullptr, bytes, PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (topology_mapping == MAP_FAILED) {
        std::cerr << "topology test mmap failed\n";
        return 1;
    }
    NameAnonymousVma(topology_mapping, bytes, "axiom-trl-topology");
    auto* topology_pages =
        static_cast<volatile std::uint8_t*>(topology_mapping);
    for (std::size_t offset = 0; offset < bytes; offset += 4096)
        topology_pages[offset] = 1;
    const auto with_topology = axiom::ReadProcessMemorySnapshot();
    const uint64_t topology_growth =
        with_topology.axiom_trl_topology.rss_kib >=
                before.axiom_trl_topology.rss_kib
            ? with_topology.axiom_trl_topology.rss_kib -
                  before.axiom_trl_topology.rss_kib
            : 0;
    ::munmap(topology_mapping, bytes);

    if (!after.valid || after.Classified().rss_kib != after.total.rss_kib ||
        after.Classified().virtual_kib != after.total.virtual_kib) {
        std::cerr << "post-mmap smaps ledger is incomplete\n";
        return 1;
    }
    if (reader_growth < 1536) {
        std::cerr << "named VMA residency was not attributed: growth_kib="
                  << reader_growth << '\n';
        return 1;
    }
    if (route_scratch_growth < 1536 ||
        with_route_scratch.Classified().rss_kib !=
            with_route_scratch.total.rss_kib ||
        with_route_scratch.Classified().virtual_kib !=
            with_route_scratch.total.virtual_kib) {
        std::cerr << "route scratch VMA was not attributed: growth_kib="
                  << route_scratch_growth << '\n';
        return 1;
    }
    if (topology_growth < 1536 ||
        with_topology.Classified().rss_kib != with_topology.total.rss_kib ||
        with_topology.Classified().virtual_kib !=
            with_topology.total.virtual_kib) {
        std::cerr << "TRL topology VMA was not attributed: growth_kib="
                  << topology_growth << '\n';
        return 1;
    }
    if (!CheckResidentSnapshots()) {
        std::cerr << "resident-only process ledger test failed\n";
        return 1;
    }
    std::cout << "Process memory ledger test passed\n";
    return 0;
}
