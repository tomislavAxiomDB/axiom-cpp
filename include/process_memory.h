#ifndef AXIOM_PROCESS_MEMORY_H
#define AXIOM_PROCESS_MEMORY_H

#include <cstdint>
#include <string>

namespace axiom {

struct VmaMemoryUsage {
    uint64_t virtual_kib = 0;
    uint64_t rss_kib = 0;
    uint64_t pss_kib = 0;
    uint64_t anonymous_kib = 0;
    uint64_t private_clean_kib = 0;
    uint64_t private_dirty_kib = 0;
    uint64_t shared_clean_kib = 0;
    uint64_t shared_dirty_kib = 0;
    uint64_t swap_kib = 0;
    uint64_t vmas = 0;

    VmaMemoryUsage& operator+=(const VmaMemoryUsage& other);
};

// Physical process-memory ledger built from one /proc/self/smaps pass. Every
// VMA is assigned to exactly one leaf category; Classified() must therefore
// equal total. Logical Axiom/Rinne ownership is reported separately by their
// native counters and must not be added to this physical total again.
struct ProcessMemorySnapshot {
    bool valid = false;
    VmaMemoryUsage total;

    VmaMemoryUsage rinne_megaslab;
    VmaMemoryUsage rinne_slab_meta;
    VmaMemoryUsage rinne_handle_table;
    VmaMemoryUsage rinne_pin_registry;
    VmaMemoryUsage rinne_pin_tables;
    VmaMemoryUsage rinne_large_regions;
    VmaMemoryUsage rinne_large_stacks;
    VmaMemoryUsage rinne_other;

    VmaMemoryUsage axiom_mmap_large;
    VmaMemoryUsage axiom_memtable_arena;
    VmaMemoryUsage axiom_memtable_records;
    VmaMemoryUsage axiom_memtable_aux;
    VmaMemoryUsage axiom_reader_buffers;
    VmaMemoryUsage axiom_reader_work;
    VmaMemoryUsage axiom_flush_write_buffers;
    VmaMemoryUsage axiom_compaction_write_buffers;
    VmaMemoryUsage axiom_wal_buffers;
    VmaMemoryUsage axiom_flush_work;
    VmaMemoryUsage axiom_compaction_work;
    VmaMemoryUsage axiom_route_scratch;
    VmaMemoryUsage axiom_trl_topology;
    VmaMemoryUsage axiom_trl_work;
    VmaMemoryUsage axiom_other;

    // glibc's main arena is the kernel-labelled [heap] VMA.  Non-main
    // arenas are anonymous 64 MiB heap regions; their committed and reserved
    // portions are kept separate so the committed VA can be reconciled
    // exactly against mallinfo2().arena.
    VmaMemoryUsage heap;
    VmaMemoryUsage glibc_nonmain_arenas;
    VmaMemoryUsage glibc_nonmain_arena_reservations;

    VmaMemoryUsage thread_stacks;
    VmaMemoryUsage thread_stack_guards;

    // Exhaustive fact-based leaves for anonymous VMAs whose owner has not
    // supplied a kernel VMA name.  These names describe what smaps proves;
    // they deliberately do not invent an allocation owner.
    VmaMemoryUsage anonymous_rw_large;
    VmaMemoryUsage anonymous_rw_medium;
    VmaMemoryUsage anonymous_rw_small;
    VmaMemoryUsage anonymous_read_only;
    VmaMemoryUsage anonymous_executable;
    VmaMemoryUsage anonymous_no_access;
    VmaMemoryUsage named_anonymous_other;

    VmaMemoryUsage file_backed;
    VmaMemoryUsage special;

    // Allocator totals captured adjacent to the smaps pass.  arena ==
    // inuse + free on glibc.  glibc_arena_vma_gap_bytes compares arena with
    // [heap] plus the committed non-main-arena VMAs; zero is exact physical/
    // logical reconciliation, not an estimate.
    bool glibc_counters_valid = false;
    bool glibc_arena_vma_exact = false;
    uint64_t glibc_arena_bytes = 0;
    uint64_t glibc_mmap_bytes = 0;
    uint64_t glibc_mmap_count = 0;
    uint64_t glibc_inuse_bytes = 0;
    uint64_t glibc_free_bytes = 0;
    int64_t glibc_arena_vma_gap_bytes = 0;

    [[nodiscard]] VmaMemoryUsage RinneTotal() const;
    [[nodiscard]] VmaMemoryUsage AxiomMappedTotal() const;
    [[nodiscard]] VmaMemoryUsage GlibcArenaTotal() const;
    [[nodiscard]] VmaMemoryUsage AnonymousOtherTotal() const;
    [[nodiscard]] VmaMemoryUsage Classified() const;
};

[[nodiscard]] ProcessMemorySnapshot ReadProcessMemorySnapshot();
[[nodiscard]] ProcessMemorySnapshot ReadProcessMemorySnapshotFile(
    const std::string& smaps_path);

}  // namespace axiom

#endif  // AXIOM_PROCESS_MEMORY_H
