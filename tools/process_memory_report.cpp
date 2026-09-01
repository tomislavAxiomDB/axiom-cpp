#include "process_memory.h"

#include <cstdint>
#include <iostream>
#include <string>

namespace {

void PrintUsage(const char* category, const axiom::VmaMemoryUsage& usage) {
    std::cout << category << '\t' << usage.rss_kib << '\t'
              << usage.virtual_kib << '\t' << usage.pss_kib << '\t'
              << usage.anonymous_kib << '\t' << usage.private_clean_kib
              << '\t' << usage.private_dirty_kib << '\t'
              << usage.shared_clean_kib << '\t' << usage.shared_dirty_kib
              << '\t' << usage.swap_kib << '\t' << usage.vmas << '\n';
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: axiom-memory-report <smaps-file>\n";
        return 2;
    }
    const auto snapshot = axiom::ReadProcessMemorySnapshotFile(argv[1]);
    if (!snapshot.valid) {
        std::cerr << "unable to parse smaps file: " << argv[1] << '\n';
        return 1;
    }
    const auto classified = snapshot.Classified();
    const int64_t rss_gap = static_cast<int64_t>(snapshot.total.rss_kib) -
                            static_cast<int64_t>(classified.rss_kib);
    const int64_t va_gap = static_cast<int64_t>(snapshot.total.virtual_kib) -
                           static_cast<int64_t>(classified.virtual_kib);

    std::cout << "category\trss_kib\tva_kib\tpss_kib\tanonymous_kib"
                 "\tprivate_clean_kib\tprivate_dirty_kib"
                 "\tshared_clean_kib\tshared_dirty_kib\tswap_kib\tvmas\n";
    PrintUsage("rinne_megaslab", snapshot.rinne_megaslab);
    PrintUsage("rinne_slab_meta", snapshot.rinne_slab_meta);
    PrintUsage("rinne_handle_table", snapshot.rinne_handle_table);
    PrintUsage("rinne_pin_registry", snapshot.rinne_pin_registry);
    PrintUsage("rinne_pin_tables", snapshot.rinne_pin_tables);
    PrintUsage("rinne_large_regions", snapshot.rinne_large_regions);
    PrintUsage("rinne_large_stacks", snapshot.rinne_large_stacks);
    PrintUsage("rinne_other", snapshot.rinne_other);
    PrintUsage("axiom_mmap_large", snapshot.axiom_mmap_large);
    PrintUsage("axiom_memtable_arena", snapshot.axiom_memtable_arena);
    PrintUsage("axiom_memtable_records", snapshot.axiom_memtable_records);
    PrintUsage("axiom_memtable_aux", snapshot.axiom_memtable_aux);
    PrintUsage("axiom_reader_buffers", snapshot.axiom_reader_buffers);
    PrintUsage("axiom_reader_work", snapshot.axiom_reader_work);
    PrintUsage("axiom_flush_write_buffers",
               snapshot.axiom_flush_write_buffers);
    PrintUsage("axiom_compaction_write_buffers",
               snapshot.axiom_compaction_write_buffers);
    PrintUsage("axiom_wal_buffers", snapshot.axiom_wal_buffers);
    PrintUsage("axiom_flush_work", snapshot.axiom_flush_work);
    PrintUsage("axiom_compaction_work", snapshot.axiom_compaction_work);
    PrintUsage("axiom_route_scratch", snapshot.axiom_route_scratch);
    PrintUsage("axiom_trl_topology", snapshot.axiom_trl_topology);
    PrintUsage("axiom_trl_work", snapshot.axiom_trl_work);
    PrintUsage("axiom_other", snapshot.axiom_other);
    PrintUsage("glibc_main_arena", snapshot.heap);
    PrintUsage("glibc_nonmain_arenas", snapshot.glibc_nonmain_arenas);
    PrintUsage("glibc_nonmain_arena_reservations",
               snapshot.glibc_nonmain_arena_reservations);
    PrintUsage("thread_stacks", snapshot.thread_stacks);
    PrintUsage("thread_stack_guards", snapshot.thread_stack_guards);
    PrintUsage("anonymous_rw_large", snapshot.anonymous_rw_large);
    PrintUsage("anonymous_rw_medium", snapshot.anonymous_rw_medium);
    PrintUsage("anonymous_rw_small", snapshot.anonymous_rw_small);
    PrintUsage("anonymous_read_only", snapshot.anonymous_read_only);
    PrintUsage("anonymous_executable", snapshot.anonymous_executable);
    PrintUsage("anonymous_no_access", snapshot.anonymous_no_access);
    PrintUsage("named_anonymous_other", snapshot.named_anonymous_other);
    PrintUsage("file_backed", snapshot.file_backed);
    PrintUsage("special", snapshot.special);
    PrintUsage("classified_total", classified);
    PrintUsage("smaps_total", snapshot.total);
    std::cout << "reconciliation\trss_gap_kib=" << rss_gap
              << "\tva_gap_kib=" << va_gap
              << "\tvalid=" << ((rss_gap == 0 && va_gap == 0) ? 1 : 0)
              << '\n';
    return rss_gap == 0 && va_gap == 0 ? 0 : 1;
}
