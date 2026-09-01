#include "process_memory.h"
#include "vma_name.h"

#include <cstdint>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <sys/mman.h>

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
    if (!synthetic.valid ||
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
        volatile std::uint8_t pages[256 * 1024]{};
        for (std::size_t offset = 0; offset < sizeof(pages); offset += 4096)
            pages[offset] = 1;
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
    std::cout << "Process memory ledger test passed\n";
    return 0;
}
