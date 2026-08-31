#ifndef AXIOM_PROCESS_MEMORY_H
#define AXIOM_PROCESS_MEMORY_H

#include <cstdint>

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
    VmaMemoryUsage axiom_reader_buffers;
    VmaMemoryUsage axiom_other;

    VmaMemoryUsage heap;
    VmaMemoryUsage thread_stacks;
    VmaMemoryUsage other_anonymous;
    VmaMemoryUsage file_backed;
    VmaMemoryUsage special;

    [[nodiscard]] VmaMemoryUsage RinneTotal() const;
    [[nodiscard]] VmaMemoryUsage AxiomMappedTotal() const;
    [[nodiscard]] VmaMemoryUsage Classified() const;
};

[[nodiscard]] ProcessMemorySnapshot ReadProcessMemorySnapshot();

}  // namespace axiom

#endif  // AXIOM_PROCESS_MEMORY_H
