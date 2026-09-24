#include "memory_ledger.h"

#include "database.h"
#include "heap_accounting.h"
#include "process_memory.h"
#include "rinne_rt.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <malloc.h>
#include <sstream>
#include <utility>

namespace ycsbc {
namespace {

struct ProcStats {
  uint64_t vm_size_kib = 0;
  uint64_t vm_rss_kib = 0;
  uint64_t vm_hwm_kib = 0;
  uint64_t rss_anon_kib = 0;
  uint64_t rss_file_kib = 0;
  uint64_t rss_shmem_kib = 0;
  uint64_t threads = 0;
};

uint64_t ParseKib(const std::string& line) {
  uint64_t value = 0;
  for (const char c : line) {
    if (c >= '0' && c <= '9') value = value * 10 + (c - '0');
  }
  return value;
}

ProcStats ReadProcStats() {
  ProcStats stats;
  std::ifstream input("/proc/self/status");
  std::string line;
  while (std::getline(input, line)) {
    if (line.rfind("VmSize:", 0) == 0)
      stats.vm_size_kib = ParseKib(line);
    else if (line.rfind("VmRSS:", 0) == 0)
      stats.vm_rss_kib = ParseKib(line);
    else if (line.rfind("VmHWM:", 0) == 0)
      stats.vm_hwm_kib = ParseKib(line);
    else if (line.rfind("RssAnon:", 0) == 0)
      stats.rss_anon_kib = ParseKib(line);
    else if (line.rfind("RssFile:", 0) == 0)
      stats.rss_file_kib = ParseKib(line);
    else if (line.rfind("RssShmem:", 0) == 0)
      stats.rss_shmem_kib = ParseKib(line);
    else if (line.rfind("Threads:", 0) == 0)
      stats.threads = ParseKib(line);
  }
  return stats;
}

struct RoutingLogical {
  uint64_t bytes = 0;
  uint64_t bytes_with_fences = 0;
  uint64_t entries = 0;
  uint64_t physical_routes = 0;
  uint64_t duplicate_entries = 0;
  uint64_t staging_entries = 0;
  uint64_t retiring_entries = 0;
  uint64_t buffer_used_bytes = 0;
  uint64_t buffer_cap_bytes = 0;
  uint64_t staging_buffer_cap_bytes = 0;
  uint64_t table_bytes = 0;
  uint64_t main_table_bytes = 0;
  uint64_t staging_table_bytes = 0;
  uint64_t empty_table_bytes = 0;
  uint64_t segment_slack_bytes = 0;
  uint64_t lock_bytes = 0;
  uint64_t chunk_segment_requested_bytes = 0;
  uint64_t chunk_segment_allocation_bytes = 0;
  uint64_t chunk_segment_allocator_overhead_bytes = 0;
  uint64_t chunk_directory_requested_bytes = 0;
  uint64_t chunk_directory_allocation_bytes = 0;
  uint64_t chunk_directory_allocator_overhead_bytes = 0;
  uint64_t lock_allocation_bytes = 0;
  uint64_t lock_allocator_overhead_bytes = 0;
  uint64_t migration_authority_requested_bytes = 0;
  uint64_t migration_authority_allocation_bytes = 0;
  uint64_t migration_authority_allocator_overhead_bytes = 0;
  uint64_t migration_retirement_requested_bytes = 0;
  uint64_t migration_retirement_allocation_bytes = 0;
  uint64_t migration_retirement_allocator_overhead_bytes = 0;
  uint64_t migration_old_segments_detached = 0;
  uint64_t migration_old_segment_bytes_detached = 0;
  uint64_t topology_malloc_allocation_bytes = 0;
  uint64_t topology_allocation_bytes = 0;
  uint64_t rinne_rss_bytes = 0;
  uint64_t route_scratch_reserved_bytes = 0;
  uint64_t route_scratch_reserved_peak_bytes = 0;
  uint64_t route_map_debt_reserved_bytes = 0;
  uint64_t route_map_debt_reserved_peak_bytes = 0;
  uint64_t route_map_transient_reserved_bytes = 0;
  uint64_t route_map_transient_reserved_peak_bytes = 0;
  uint64_t route_gate_reserved_bytes = 0;
  uint64_t route_gate_reserved_peak_bytes = 0;
  uint64_t route_memory_sequence = 0;
  uint64_t accounted_bytes = 0;
  uint64_t accounted_bytes_with_fences = 0;
  uint64_t bucket_metadata_allocation_bytes = 0;
  uint64_t run_metadata_io_allocation_bytes = 0;
  uint64_t migration_flips = 0;
  bool fence_stable = false;
  bool bucket_metadata_stable = false;
  bool run_metadata_io_stable = false;
  bool route_memory_stable = false;
  bool migrating = false;
};

bool SameFences(const axiom::Database::FenceMemory& a,
                const axiom::Database::FenceMemory& b) {
  return a.compressed_chunk_seps == b.compressed_chunk_seps &&
         a.restart_chunk_seps == b.restart_chunk_seps &&
         a.legacy_chunk_seps == b.legacy_chunk_seps &&
         a.restart_chunks == b.restart_chunks &&
         a.legacy_chunks == b.legacy_chunks &&
         a.inter_chunk_seps == b.inter_chunk_seps &&
         a.fence_pointers_raw == b.fence_pointers_raw &&
         a.valid_bitmaps == b.valid_bitmaps &&
         a.sstable_ids == b.sstable_ids &&
         a.chunk_structs == b.chunk_structs && a.total == b.total &&
         a.buckets == b.buckets;
}

bool SameBucketMetadataHeapState(
    const axiom::BucketMetadataHeapStats& a,
    const axiom::BucketMetadataHeapStats& b) {
  return a.current_requested_bytes == b.current_requested_bytes &&
         a.current_usable_bytes == b.current_usable_bytes &&
         a.current_chunk_bytes == b.current_chunk_bytes &&
         a.current_allocations == b.current_allocations &&
         a.allocation_calls == b.allocation_calls &&
         a.deallocation_calls == b.deallocation_calls &&
         a.current_fence_image_requested_bytes ==
             b.current_fence_image_requested_bytes &&
         a.current_fence_image_usable_bytes ==
             b.current_fence_image_usable_bytes &&
         a.current_fence_image_chunk_bytes ==
             b.current_fence_image_chunk_bytes &&
         a.current_fence_images == b.current_fence_images &&
         a.fence_image_allocation_calls ==
             b.fence_image_allocation_calls &&
         a.fence_image_deallocation_calls ==
             b.fence_image_deallocation_calls;
}

bool SameTrackedHeapState(const axiom::TrackedHeapSnapshot& a,
                          const axiom::TrackedHeapSnapshot& b) {
  return a.sequence == b.sequence;
}

bool SameTrackedHeapAllocationState(
    const axiom::TrackedHeapAllocationStats& a,
    const axiom::TrackedHeapAllocationStats& b) {
  return a.current_requested_bytes == b.current_requested_bytes &&
         a.current_usable_bytes == b.current_usable_bytes &&
         a.current_chunk_bytes == b.current_chunk_bytes &&
         a.current_allocations == b.current_allocations &&
         a.allocation_calls == b.allocation_calls &&
         a.deallocation_calls == b.deallocation_calls;
}

int64_t SignedDifference(uint64_t lhs, uint64_t rhs) {
  if (lhs >= rhs) {
    const uint64_t delta = lhs - rhs;
    return delta > static_cast<uint64_t>(INT64_MAX)
        ? INT64_MAX : static_cast<int64_t>(delta);
  }
  const uint64_t delta = rhs - lhs;
  return delta > static_cast<uint64_t>(INT64_MAX)
      ? INT64_MIN : -static_cast<int64_t>(delta);
}

struct LedgerSnapshot {
  uint64_t sequence = 0;
  uint64_t unix_ms = 0;
  uint64_t elapsed_ms = 0;
  uint64_t capture_ms = 0;
  std::string label;
  ProcStats proc_before;
  ProcStats proc_after;
  axiom::ProcessMemorySnapshot process;
  rinne_memory_stats rinne{};
  axiom::Database::MemtableMemoryStats memtables;
  axiom::Database::MemtablePipelineStats pipeline;
  axiom::Database::FenceMemory fences;
  axiom::BucketMetadataHeapStats bucket_metadata_heap;
  axiom::TrackedHeapSnapshot tracked_heap;
  bool bucket_metadata_malloc_pair_stable = false;
  bool tracked_heap_malloc_pair_stable = false;
  bool malloc_attribution_pair_stable = false;
  RoutingLogical routing;
  uint64_t malloc_arena = 0;
  uint64_t malloc_mmap = 0;
  uint64_t malloc_mmap_count = 0;
  uint64_t malloc_inuse = 0;
  uint64_t malloc_free = 0;
  uint64_t malloc_attributed_chunk_bytes = 0;
  int64_t malloc_inuse_residual_after_attributed_chunks = 0;
  int64_t malloc_arena_vma_gap = 0;
  bool malloc_arena_vma_exact = false;
};

void AppendUsageHeader(std::ostream& out, const char* prefix) {
  out << '\t' << prefix << "_rss_kib"
      << '\t' << prefix << "_va_kib";
}

void AppendUsage(std::ostream& out, const axiom::VmaMemoryUsage& usage) {
  out << '\t' << usage.rss_kib << '\t' << usage.virtual_kib;
}

void AppendTrackedHeapHeader(std::ostream& out, const char* prefix) {
  out << '\t' << prefix << "_current_requested_bytes"
      << '\t' << prefix << "_current_usable_bytes"
      << '\t' << prefix << "_current_chunk_bytes"
      << '\t' << prefix << "_peak_requested_bytes"
      << '\t' << prefix << "_peak_usable_bytes"
      << '\t' << prefix << "_peak_chunk_bytes"
      << '\t' << prefix << "_current_allocations"
      << '\t' << prefix << "_peak_allocations"
      << '\t' << prefix << "_allocation_calls"
      << '\t' << prefix << "_deallocation_calls";
}

void AppendTrackedHeapStats(
    std::ostream& out, const axiom::TrackedHeapAllocationStats& stats) {
  out << '\t' << stats.current_requested_bytes
      << '\t' << stats.current_usable_bytes
      << '\t' << stats.current_chunk_bytes
      << '\t' << stats.peak_requested_bytes
      << '\t' << stats.peak_usable_bytes
      << '\t' << stats.peak_chunk_bytes
      << '\t' << stats.current_allocations
      << '\t' << stats.peak_allocations
      << '\t' << stats.allocation_calls
      << '\t' << stats.deallocation_calls;
}

std::string Header() {
  std::ostringstream out;
  out << "sequence\tunix_ms\telapsed_ms\tcapture_ms\tlabel"
      << "\tvmrss_before_kib\tvmrss_after_kib\tvmhwm_kib\tvmsize_kib"
      << "\trssanon_kib\trssfile_kib\trssshmem_kib\tthreads"
      << "\tphysical_rss_kib\tphysical_pss_kib\tphysical_anonymous_kib"
      << "\tphysical_private_dirty_kib\tvmrss_physical_gap_kib"
      << "\tclassified_rss_kib\tclassified_va_kib"
      << "\tphysical_rss_reconciliation_gap_kib"
      << "\tphysical_va_reconciliation_gap_kib";
  AppendUsageHeader(out, "rinne_total");
  AppendUsageHeader(out, "rinne_megaslab");
  AppendUsageHeader(out, "rinne_slab_meta");
  AppendUsageHeader(out, "rinne_handle_table");
  AppendUsageHeader(out, "rinne_pin_registry");
  AppendUsageHeader(out, "rinne_pin_tables");
  AppendUsageHeader(out, "rinne_large_regions");
  AppendUsageHeader(out, "rinne_large_stacks");
  AppendUsageHeader(out, "rinne_other");
  AppendUsageHeader(out, "axiom_named_total");
  AppendUsageHeader(out, "axiom_mmap_large");
  AppendUsageHeader(out, "axiom_memtable_arena");
  AppendUsageHeader(out, "axiom_memtable_records");
  AppendUsageHeader(out, "axiom_memtable_aux");
  AppendUsageHeader(out, "axiom_reader_buffers");
  AppendUsageHeader(out, "axiom_reader_work");
  AppendUsageHeader(out, "axiom_flush_write_buffers");
  AppendUsageHeader(out, "axiom_compaction_write_buffers");
  AppendUsageHeader(out, "axiom_wal_buffers");
  AppendUsageHeader(out, "axiom_flush_work");
  AppendUsageHeader(out, "axiom_compaction_work");
  AppendUsageHeader(out, "axiom_route_scratch");
  AppendUsageHeader(out, "axiom_trl_topology");
  AppendUsageHeader(out, "axiom_trl_work");
  AppendUsageHeader(out, "axiom_other");
  AppendUsageHeader(out, "glibc_arena_total");
  AppendUsageHeader(out, "heap");
  AppendUsageHeader(out, "glibc_nonmain_arena");
  AppendUsageHeader(out, "glibc_nonmain_arena_reservation");
  AppendUsageHeader(out, "thread_stacks");
  AppendUsageHeader(out, "thread_stack_guards");
  AppendUsageHeader(out, "anonymous_rw_large");
  AppendUsageHeader(out, "anonymous_rw_medium");
  AppendUsageHeader(out, "anonymous_rw_small");
  AppendUsageHeader(out, "anonymous_read_only");
  AppendUsageHeader(out, "anonymous_executable");
  AppendUsageHeader(out, "anonymous_no_access");
  AppendUsageHeader(out, "named_anonymous_other");
  // Compatibility aggregate for old analyses.  It is not a physical leaf and
  // is therefore never added to Classified().
  AppendUsageHeader(out, "other_anonymous");
  AppendUsageHeader(out, "file_backed");
  AppendUsageHeader(out, "special");
  out << "\trinne_active_slab_count\trinne_active_slab_bytes"
      << "\trinne_ghost_slab_count\trinne_ghost_slab_bytes"
      << "\trinne_recycled_slab_count\trinne_recycled_slab_bytes"
      << "\trinne_megaslab_reserved_bytes\trinne_megaslab_claimed_bytes"
      << "\trinne_megaslabs_with_claims\trinne_meta_reserved_bytes"
      << "\trinne_meta_highwater_bytes\trinne_hte_reserved_bytes"
      << "\trinne_hte_highwater_bytes\trinne_handle_highwater"
      << "\trinne_handle_max_issued\trinne_handle_live"
      << "\trinne_handle_peak_live\trinne_handle_fresh_allocations"
      << "\trinne_handle_recycled_allocations\trinne_handle_retirements"
      << "\trinne_pin_registry_reserved_bytes\trinne_pin_registry_threads"
      << "\trinne_pin_table_mapped_bytes\trinne_pin_table_mapped_count"
      << "\trinne_large_live_regions\trinne_large_live_reserved_bytes"
      << "\trinne_large_cached_regions\trinne_large_cached_reserved_bytes"
      << "\trinne_large_stack_reserved_bytes"
      << "\trinne_large_stack_highwater_bytes\trinne_pool_object_bytes"
      << "\trinne_decommit_queue_bytes"
      << "\tactive_memtable_total\tactive_memtable_budgeted"
      << "\tactive_memtable_arena\tactive_memtable_records"
      << "\tactive_memtable_slots\tactive_memtable_record_directory"
      << "\timmutable_memtable_total\timmutable_memtable_budgeted"
      << "\timmutable_memtable_arena\timmutable_memtable_records"
      << "\timmutable_memtable_slots\timmutable_memtable_record_directory"
      << "\tpooled_memtable_total\tpooled_memtable_objects"
      << "\trecycled_memtable_slab_bytes\tmemtable_reservation_limit"
      << "\tresident_pipeline_limit\tcompaction_workspace_limit"
      << "\tmemtable_reserved_now"
      << "\tmemtable_reserved_peak\tmemtable_live_reservations"
      << "\tmemtable_peak_live_reservations"
      << "\tcompaction_workspace_reserved_now"
      << "\tcompaction_workspace_reserved_peak"
      << "\tcompaction_workspace_live_reservations"
      << "\tcompaction_workspace_peak_live_reservations"
      << "\tcompaction_workspace_pending_bytes"
      << "\tcompaction_workspace_grant_count"
      << "\tcompaction_workspace_wait_count"
      << "\tcompaction_workspace_wait_ns"
      << "\tcompaction_workspace_cancel_count"
      << "\trouting_bytes\trouting_bytes_with_fences"
      << "\trouting_entries\trouting_physical_routes"
      << "\trouting_duplicate_entries\trouting_staging_entries"
      << "\trouting_retiring_entries\trouting_buffer_used_bytes"
      << "\trouting_buffer_cap_bytes\trouting_staging_buffer_cap_bytes"
      << "\trouting_table_bytes\trouting_main_table_bytes"
      << "\trouting_staging_table_bytes\trouting_empty_table_bytes"
      << "\trouting_segment_slack_bytes\trouting_lock_bytes"
      << "\trouting_chunk_segment_requested_bytes"
      << "\trouting_chunk_segment_allocation_bytes"
      << "\trouting_chunk_segment_allocator_overhead_bytes"
      << "\trouting_chunk_directory_requested_bytes"
      << "\trouting_chunk_directory_allocation_bytes"
      << "\trouting_chunk_directory_allocator_overhead_bytes"
      << "\trouting_lock_allocation_bytes"
      << "\trouting_lock_allocator_overhead_bytes"
      << "\trouting_migration_authority_requested_bytes"
      << "\trouting_migration_authority_allocation_bytes"
      << "\trouting_migration_authority_allocator_overhead_bytes"
      << "\trouting_migration_retirement_requested_bytes"
      << "\trouting_migration_retirement_allocation_bytes"
      << "\trouting_migration_retirement_allocator_overhead_bytes"
      << "\trouting_migration_old_segments_detached"
      << "\trouting_migration_old_segment_bytes_detached"
      << "\trouting_topology_malloc_allocation_bytes"
      << "\trouting_topology_allocation_bytes\trouting_rinne_rss_bytes"
      << "\trouting_route_scratch_reserved_bytes"
      << "\trouting_route_scratch_reserved_peak_bytes"
      << "\trouting_route_map_debt_reserved_bytes"
      << "\trouting_route_map_debt_reserved_peak_bytes"
      << "\trouting_route_map_transient_reserved_bytes"
      << "\trouting_route_map_transient_reserved_peak_bytes"
      << "\trouting_route_gate_reserved_bytes"
      << "\trouting_route_gate_reserved_peak_bytes"
      << "\trouting_route_memory_sequence"
      << "\trouting_accounted_bytes\trouting_accounted_bytes_with_fences"
      << "\trouting_bucket_metadata_allocation_bytes"
      << "\trouting_run_metadata_io_allocation_bytes"
      << "\trouting_bpe_physical\tfence_bpe_physical"
      << "\trouting_bpe_with_fences"
      << "\trouting_migration_flips\trouting_migrating"
      << "\trouting_fence_stable\trouting_bucket_metadata_stable"
      << "\trouting_run_metadata_io_stable"
      << "\trouting_route_memory_stable"
      << "\tfence_total_bytes"
      << "\tfence_encoded_bytes\tfence_inter_chunk_bytes"
      << "\tfence_pointer_bytes\tfence_bitmap_bytes"
      << "\tfence_sstable_id_bytes\tfence_chunk_struct_bytes"
      << "\tfence_buckets"
      << "\tbucket_metadata_heap_current_requested_bytes"
      << "\tbucket_metadata_heap_current_usable_bytes"
      << "\tbucket_metadata_heap_current_chunk_bytes"
      << "\tbucket_metadata_heap_peak_requested_bytes"
      << "\tbucket_metadata_heap_peak_usable_bytes"
      << "\tbucket_metadata_heap_peak_chunk_bytes"
      << "\tbucket_metadata_heap_current_allocations"
      << "\tbucket_metadata_heap_peak_allocations"
      << "\tbucket_metadata_heap_allocation_calls"
      << "\tbucket_metadata_heap_deallocation_calls"
      << "\tbucket_metadata_fence_image_current_requested_bytes"
      << "\tbucket_metadata_fence_image_current_usable_bytes"
      << "\tbucket_metadata_fence_image_current_chunk_bytes"
      << "\tbucket_metadata_fence_image_peak_requested_bytes"
      << "\tbucket_metadata_fence_image_peak_usable_bytes"
      << "\tbucket_metadata_fence_image_peak_chunk_bytes"
      << "\tbucket_metadata_fence_image_current_allocations"
      << "\tbucket_metadata_fence_image_peak_allocations"
      << "\tbucket_metadata_fence_image_allocation_calls"
      << "\tbucket_metadata_fence_image_deallocation_calls"
      << "\tbucket_metadata_malloc_pair_stable";
  AppendTrackedHeapHeader(out, "tracked_heap_total");
  AppendTrackedHeapHeader(out, "route_direct_scratch_heap");
  AppendTrackedHeapHeader(out, "route_producer_staging_heap");
  AppendTrackedHeapHeader(out, "run_metadata_io_heap");
  out << "\ttracked_heap_sequence"
      << "\ttracked_heap_malloc_pair_stable"
      << "\tmalloc_attribution_pair_stable"
      << "\tmalloc_attributed_chunk_bytes"
      << "\tmalloc_inuse_residual_after_attributed_chunks"
      << "\tmalloc_arena\tmalloc_mmap\tmalloc_mmap_count"
      << "\tmalloc_inuse\tmalloc_free\tmalloc_arena_vma_gap_bytes"
      << "\tmalloc_arena_vma_exact\tmemory_source\tfull_details_valid"
      << "\tresident_scan_calls\tresident_scan_max_ns"
      << "\tcache_pipeline_reserved_now\tcache_pipeline_reserved_peak"
      << "\tcache_pipeline_reclaims\tcache_pipeline_reclaim_ns"
      << "\tprepared_memtable_sets\tprepared_memtable_total";
  return out.str();
}

std::string Row(const LedgerSnapshot& s) {
  const auto rinne_physical = s.process.RinneTotal();
  const auto axiom_physical = s.process.AxiomMappedTotal();
  const auto glibc_arena_physical = s.process.GlibcArenaTotal();
  const auto anonymous_other = s.process.AnonymousOtherTotal();
  const auto classified = s.process.Classified();
  const int64_t rss_gap = static_cast<int64_t>(s.proc_after.vm_rss_kib) -
                          static_cast<int64_t>(s.process.total.rss_kib);
  const int64_t classified_rss_gap =
      static_cast<int64_t>(s.process.total.rss_kib) -
      static_cast<int64_t>(classified.rss_kib);
  const int64_t classified_va_gap =
      static_cast<int64_t>(s.process.total.virtual_kib) -
      static_cast<int64_t>(classified.virtual_kib);
  const auto& r = s.rinne;
  const auto& m = s.memtables;
  const auto& p = s.pipeline;
  const auto& route = s.routing;
  const auto& f = s.fences;
  const auto& b = s.bucket_metadata_heap;
  const auto tracked_total = s.tracked_heap.Total();
  const auto& route_direct = s.tracked_heap.Get(
      axiom::TrackedHeapTag::kRouteDirectScratch);
  const auto& route_staging = s.tracked_heap.Get(
      axiom::TrackedHeapTag::kRouteProducerStaging);
  const auto& run_metadata = s.tracked_heap.Get(
      axiom::TrackedHeapTag::kRunMetadataIo);
  const auto bits_per_route = [&route](uint64_t bytes) {
    return route.physical_routes == 0
               ? 0.0
               : 8.0 * static_cast<double>(bytes) /
                     static_cast<double>(route.physical_routes);
  };
  std::ostringstream out;
  out << s.sequence << '\t' << s.unix_ms << '\t' << s.elapsed_ms << '\t'
      << s.capture_ms << '\t' << s.label << '\t'
      << s.proc_before.vm_rss_kib << '\t' << s.proc_after.vm_rss_kib << '\t'
      << s.proc_after.vm_hwm_kib << '\t' << s.proc_after.vm_size_kib << '\t'
      << s.proc_after.rss_anon_kib << '\t' << s.proc_after.rss_file_kib << '\t'
      << s.proc_after.rss_shmem_kib << '\t' << s.proc_after.threads << '\t'
      << s.process.total.rss_kib << '\t'
      << (s.process.full_details_valid ? std::to_string(s.process.total.pss_kib) : "NA") << '\t'
      << s.process.total.anonymous_kib << '\t'
      << (s.process.full_details_valid ? std::to_string(s.process.total.private_dirty_kib) : "NA")
      << '\t' << rss_gap << '\t'
      << classified.rss_kib << '\t' << classified.virtual_kib << '\t'
      << classified_rss_gap << '\t' << classified_va_gap;
  AppendUsage(out, rinne_physical);
  AppendUsage(out, s.process.rinne_megaslab);
  AppendUsage(out, s.process.rinne_slab_meta);
  AppendUsage(out, s.process.rinne_handle_table);
  AppendUsage(out, s.process.rinne_pin_registry);
  AppendUsage(out, s.process.rinne_pin_tables);
  AppendUsage(out, s.process.rinne_large_regions);
  AppendUsage(out, s.process.rinne_large_stacks);
  AppendUsage(out, s.process.rinne_other);
  AppendUsage(out, axiom_physical);
  AppendUsage(out, s.process.axiom_mmap_large);
  AppendUsage(out, s.process.axiom_memtable_arena);
  AppendUsage(out, s.process.axiom_memtable_records);
  AppendUsage(out, s.process.axiom_memtable_aux);
  AppendUsage(out, s.process.axiom_reader_buffers);
  AppendUsage(out, s.process.axiom_reader_work);
  AppendUsage(out, s.process.axiom_flush_write_buffers);
  AppendUsage(out, s.process.axiom_compaction_write_buffers);
  AppendUsage(out, s.process.axiom_wal_buffers);
  AppendUsage(out, s.process.axiom_flush_work);
  AppendUsage(out, s.process.axiom_compaction_work);
  AppendUsage(out, s.process.axiom_route_scratch);
  AppendUsage(out, s.process.axiom_trl_topology);
  AppendUsage(out, s.process.axiom_trl_work);
  AppendUsage(out, s.process.axiom_other);
  AppendUsage(out, glibc_arena_physical);
  AppendUsage(out, s.process.heap);
  AppendUsage(out, s.process.glibc_nonmain_arenas);
  AppendUsage(out, s.process.glibc_nonmain_arena_reservations);
  AppendUsage(out, s.process.thread_stacks);
  AppendUsage(out, s.process.thread_stack_guards);
  AppendUsage(out, s.process.anonymous_rw_large);
  AppendUsage(out, s.process.anonymous_rw_medium);
  AppendUsage(out, s.process.anonymous_rw_small);
  AppendUsage(out, s.process.anonymous_read_only);
  AppendUsage(out, s.process.anonymous_executable);
  AppendUsage(out, s.process.anonymous_no_access);
  AppendUsage(out, s.process.named_anonymous_other);
  AppendUsage(out, anonymous_other);
  AppendUsage(out, s.process.file_backed);
  AppendUsage(out, s.process.special);
  out << '\t' << r.active_slab_count << '\t' << r.active_slab_bytes
      << '\t' << r.ghost_slab_count << '\t' << r.ghost_slab_bytes
      << '\t' << r.recycled_slab_count << '\t' << r.recycled_slab_bytes
      << '\t' << r.megaslab_reserved_bytes << '\t'
      << r.megaslab_claimed_bytes << '\t' << r.megaslabs_with_claims
      << '\t' << r.meta_reserved_bytes << '\t' << r.meta_highwater_bytes
      << '\t' << r.handle_table_reserved_bytes << '\t'
      << r.handle_table_highwater_bytes << '\t' << r.handle_highwater
      << '\t' << r.handle_max_issued << '\t' << r.handle_live << '\t'
      << r.handle_peak_live << '\t' << r.handle_fresh_allocations << '\t'
      << r.handle_recycled_allocations << '\t' << r.handle_retirements
      << '\t' << r.pin_registry_reserved_bytes << '\t'
      << r.pin_registry_threads << '\t' << r.pin_table_mapped_bytes << '\t'
      << r.pin_table_mapped_count << '\t' << r.large_live_regions << '\t'
      << r.large_live_reserved_bytes << '\t' << r.large_cached_regions
      << '\t' << r.large_cached_reserved_bytes << '\t'
      << r.large_stack_reserved_bytes << '\t'
      << r.large_stack_highwater_bytes << '\t' << r.pool_object_bytes
      << '\t' << r.decommit_queue_bytes
      << '\t' << m.active.TotalAllocated() << '\t' << m.active.BudgetedBytes()
      << '\t' << m.active.arena_allocated << '\t' << m.active.record_blocks
      << '\t' << m.active.slot_array << '\t' << m.active.record_directory
      << '\t' << m.immutable.TotalAllocated() << '\t'
      << m.immutable.BudgetedBytes() << '\t' << m.immutable.arena_allocated
      << '\t' << m.immutable.record_blocks << '\t' << m.immutable.slot_array
      << '\t' << m.immutable.record_directory << '\t'
      << m.pooled.TotalAllocated() << '\t' << m.pooled.objects << '\t'
      << m.recycled_slab_bytes << '\t' << p.pipeline_budget_bytes << '\t'
      << p.resident_pipeline_budget_bytes << '\t'
      << (p.resident_pipeline_budget_bytes >= p.pipeline_budget_bytes
              ? p.resident_pipeline_budget_bytes - p.pipeline_budget_bytes
              : 0)
      << '\t' << p.current_reserved_bytes << '\t'
      << p.peak_reserved_bytes << '\t' << p.live_reservations << '\t'
      << p.peak_live_reservations
      << '\t' << p.compaction_workspace_reserved_bytes
      << '\t' << p.compaction_workspace_peak_reserved_bytes
      << '\t' << p.compaction_workspace_live_reservations
      << '\t' << p.compaction_workspace_peak_live_reservations
      << '\t' << p.compaction_workspace_pending_bytes
      << '\t' << p.compaction_workspace_grant_count
      << '\t' << p.compaction_workspace_wait_count
      << '\t' << p.compaction_workspace_wait_ns
      << '\t' << p.compaction_workspace_cancel_count
      << '\t' << route.bytes << '\t' << route.bytes_with_fences << '\t'
      << route.entries << '\t' << route.physical_routes << '\t'
      << route.duplicate_entries << '\t' << route.staging_entries << '\t'
      << route.retiring_entries << '\t' << route.buffer_used_bytes << '\t'
      << route.buffer_cap_bytes << '\t' << route.staging_buffer_cap_bytes
      << '\t' << route.table_bytes << '\t' << route.main_table_bytes << '\t'
      << route.staging_table_bytes << '\t' << route.empty_table_bytes << '\t'
      << route.segment_slack_bytes << '\t' << route.lock_bytes << '\t'
      << route.chunk_segment_requested_bytes << '\t'
      << route.chunk_segment_allocation_bytes << '\t'
      << route.chunk_segment_allocator_overhead_bytes << '\t'
      << route.chunk_directory_requested_bytes << '\t'
      << route.chunk_directory_allocation_bytes << '\t'
      << route.chunk_directory_allocator_overhead_bytes << '\t'
      << route.lock_allocation_bytes << '\t'
      << route.lock_allocator_overhead_bytes << '\t'
      << route.migration_authority_requested_bytes << '\t'
      << route.migration_authority_allocation_bytes << '\t'
      << route.migration_authority_allocator_overhead_bytes << '\t'
      << route.migration_retirement_requested_bytes << '\t'
      << route.migration_retirement_allocation_bytes << '\t'
      << route.migration_retirement_allocator_overhead_bytes << '\t'
      << route.migration_old_segments_detached << '\t'
      << route.migration_old_segment_bytes_detached << '\t'
      << route.topology_malloc_allocation_bytes << '\t'
      << route.topology_allocation_bytes << '\t' << route.rinne_rss_bytes
      << '\t' << route.route_scratch_reserved_bytes
      << '\t' << route.route_scratch_reserved_peak_bytes
      << '\t' << route.route_map_debt_reserved_bytes
      << '\t' << route.route_map_debt_reserved_peak_bytes
      << '\t' << route.route_map_transient_reserved_bytes
      << '\t' << route.route_map_transient_reserved_peak_bytes
      << '\t' << route.route_gate_reserved_bytes
      << '\t' << route.route_gate_reserved_peak_bytes
      << '\t' << route.route_memory_sequence
      << '\t' << route.accounted_bytes << '\t'
      << route.accounted_bytes_with_fences << '\t'
      << route.bucket_metadata_allocation_bytes << '\t'
      << route.run_metadata_io_allocation_bytes << '\t'
      << std::setprecision(12)
      << bits_per_route(route.accounted_bytes) << '\t'
      << bits_per_route(route.bucket_metadata_allocation_bytes +
                        route.run_metadata_io_allocation_bytes) << '\t'
      << bits_per_route(route.accounted_bytes_with_fences) << '\t'
      << route.migration_flips << '\t' << (route.migrating ? 1 : 0) << '\t'
      << (route.fence_stable ? 1 : 0) << '\t'
      << (route.bucket_metadata_stable ? 1 : 0) << '\t'
      << (route.run_metadata_io_stable ? 1 : 0) << '\t'
      << (route.route_memory_stable ? 1 : 0) << '\t' << f.total << '\t'
      << f.compressed_chunk_seps << '\t' << f.inter_chunk_seps << '\t'
      << f.fence_pointers_raw << '\t' << f.valid_bitmaps << '\t'
      << f.sstable_ids << '\t' << f.chunk_structs << '\t' << f.buckets
      << '\t' << b.current_requested_bytes
      << '\t' << b.current_usable_bytes
      << '\t' << b.current_chunk_bytes
      << '\t' << b.peak_requested_bytes
      << '\t' << b.peak_usable_bytes
      << '\t' << b.peak_chunk_bytes
      << '\t' << b.current_allocations
      << '\t' << b.peak_allocations
      << '\t' << b.allocation_calls
      << '\t' << b.deallocation_calls
      << '\t' << b.current_fence_image_requested_bytes
      << '\t' << b.current_fence_image_usable_bytes
      << '\t' << b.current_fence_image_chunk_bytes
      << '\t' << b.peak_fence_image_requested_bytes
      << '\t' << b.peak_fence_image_usable_bytes
      << '\t' << b.peak_fence_image_chunk_bytes
      << '\t' << b.current_fence_images
      << '\t' << b.peak_fence_images
      << '\t' << b.fence_image_allocation_calls
      << '\t' << b.fence_image_deallocation_calls
      << '\t' << (s.bucket_metadata_malloc_pair_stable ? 1 : 0);
  AppendTrackedHeapStats(out, tracked_total);
  AppendTrackedHeapStats(out, route_direct);
  AppendTrackedHeapStats(out, route_staging);
  AppendTrackedHeapStats(out, run_metadata);
  out << '\t' << s.tracked_heap.sequence
      << '\t' << (s.tracked_heap_malloc_pair_stable ? 1 : 0)
      << '\t' << (s.malloc_attribution_pair_stable ? 1 : 0)
      << '\t' << s.malloc_attributed_chunk_bytes
      << '\t' << s.malloc_inuse_residual_after_attributed_chunks
      << '\t' << s.malloc_arena << '\t' << s.malloc_mmap << '\t'
      << s.malloc_mmap_count << '\t' << s.malloc_inuse << '\t'
      << s.malloc_free << '\t' << s.malloc_arena_vma_gap << '\t'
      << (s.malloc_arena_vma_exact ? 1 : 0) << '\t'
      << axiom::ProcessMemorySourceName(s.process.source) << '\t'
      << (s.process.full_details_valid ? 1 : 0) << '\t'
      << s.process.resident_scan_calls << '\t' << s.process.resident_scan_max_ns
      << '\t' << p.cache_reserved_bytes << '\t' << p.cache_peak_reserved_bytes
      << '\t' << p.cache_reclaims << '\t' << p.cache_reclaim_ns
      << '\t' << m.prepared_sets << '\t' << m.prepared.TotalAllocated();
  return out.str();
}

void PrintSnapshot(const char* prefix, const LedgerSnapshot& s) {
  if (!s.process.valid) return;
  const auto rinne_physical = s.process.RinneTotal();
  const auto axiom_physical = s.process.AxiomMappedTotal();
  const auto glibc_arena_physical = s.process.GlibcArenaTotal();
  const auto anonymous_other = s.process.AnonymousOtherTotal();
  const auto classified = s.process.Classified();
  const int64_t gap = static_cast<int64_t>(s.proc_after.vm_rss_kib) -
                      static_cast<int64_t>(s.process.total.rss_kib);
  const auto bits_per_route = [&s](uint64_t bytes) {
    return s.routing.physical_routes == 0
               ? 0.0
               : 8.0 * static_cast<double>(bytes) /
                     static_cast<double>(s.routing.physical_routes);
  };
  std::cerr << prefix << " source_label=" << s.label
            << " sequence=" << s.sequence
            << " elapsed_ms=" << s.elapsed_ms
            << " capture_ms=" << s.capture_ms
            << " vmrss_kib=" << s.proc_after.vm_rss_kib
            << " vmhwm_kib=" << s.proc_after.vm_hwm_kib
            << " memory_source=" << axiom::ProcessMemorySourceName(s.process.source)
            << " full_details_valid=" << (s.process.full_details_valid ? 1 : 0)
            << " physical_rss_kib=" << s.process.total.rss_kib
            << " vmrss_physical_gap_kib=" << gap
            << " classified_rss_kib=" << classified.rss_kib
            << " physical_rss_reconciliation_gap_kib="
            << static_cast<int64_t>(s.process.total.rss_kib) -
                   static_cast<int64_t>(classified.rss_kib)
            << " rinne_rss_kib=" << rinne_physical.rss_kib
            << " rinne_megaslab_rss_kib="
            << s.process.rinne_megaslab.rss_kib
            << " rinne_hte_rss_kib="
            << s.process.rinne_handle_table.rss_kib
            << " rinne_meta_rss_kib=" << s.process.rinne_slab_meta.rss_kib
            << " rinne_large_rss_kib="
            << s.process.rinne_large_regions.rss_kib
            << " rinne_aux_rss_kib="
            << (rinne_physical.rss_kib -
                s.process.rinne_megaslab.rss_kib -
                s.process.rinne_handle_table.rss_kib -
                s.process.rinne_slab_meta.rss_kib -
                s.process.rinne_large_regions.rss_kib)
            << " axiom_named_rss_kib=" << axiom_physical.rss_kib
            << " axiom_memtable_aux_rss_kib="
            << s.process.axiom_memtable_aux.rss_kib
            << " axiom_reader_work_rss_kib="
            << s.process.axiom_reader_work.rss_kib
            << " axiom_flush_write_buffer_rss_kib="
            << s.process.axiom_flush_write_buffers.rss_kib
            << " axiom_compaction_write_buffer_rss_kib="
            << s.process.axiom_compaction_write_buffers.rss_kib
            << " axiom_wal_buffer_rss_kib="
            << s.process.axiom_wal_buffers.rss_kib
            << " axiom_flush_work_rss_kib="
            << s.process.axiom_flush_work.rss_kib
            << " axiom_compaction_work_rss_kib="
            << s.process.axiom_compaction_work.rss_kib
            << " axiom_route_scratch_rss_kib="
            << s.process.axiom_route_scratch.rss_kib
            << " axiom_trl_topology_rss_kib="
            << s.process.axiom_trl_topology.rss_kib
            << " axiom_trl_work_rss_kib="
            << s.process.axiom_trl_work.rss_kib
            << " glibc_arena_rss_kib=" << glibc_arena_physical.rss_kib
            << " heap_rss_kib=" << s.process.heap.rss_kib
            << " glibc_nonmain_arena_rss_kib="
            << s.process.glibc_nonmain_arenas.rss_kib
            << " glibc_nonmain_arena_reservation_rss_kib="
            << s.process.glibc_nonmain_arena_reservations.rss_kib
            << " thread_stack_rss_kib=" << s.process.thread_stacks.rss_kib
            << " thread_stack_guard_rss_kib="
            << s.process.thread_stack_guards.rss_kib
            << " anonymous_rw_large_rss_kib="
            << s.process.anonymous_rw_large.rss_kib
            << " anonymous_rw_medium_rss_kib="
            << s.process.anonymous_rw_medium.rss_kib
            << " anonymous_rw_small_rss_kib="
            << s.process.anonymous_rw_small.rss_kib
            << " anonymous_read_only_rss_kib="
            << s.process.anonymous_read_only.rss_kib
            << " anonymous_executable_rss_kib="
            << s.process.anonymous_executable.rss_kib
            << " anonymous_no_access_rss_kib="
            << s.process.anonymous_no_access.rss_kib
            << " named_anonymous_other_rss_kib="
            << s.process.named_anonymous_other.rss_kib
            << " other_anon_rss_kib=" << anonymous_other.rss_kib
            << " file_rss_kib=" << s.process.file_backed.rss_kib
            << " special_rss_kib=" << s.process.special.rss_kib
            << " logical_routing_bytes=" << s.routing.bytes
            << " logical_fence_bytes=" << s.fences.total
            << " bucket_metadata_heap_current_requested_bytes="
            << s.bucket_metadata_heap.current_requested_bytes
            << " bucket_metadata_heap_current_usable_bytes="
            << s.bucket_metadata_heap.current_usable_bytes
            << " bucket_metadata_heap_current_chunk_bytes="
            << s.bucket_metadata_heap.current_chunk_bytes
            << " bucket_metadata_heap_peak_chunk_bytes="
            << s.bucket_metadata_heap.peak_chunk_bytes
            << " bucket_metadata_heap_current_allocations="
            << s.bucket_metadata_heap.current_allocations
            << " bucket_metadata_heap_peak_allocations="
            << s.bucket_metadata_heap.peak_allocations
            << " bucket_metadata_fence_image_requested_bytes="
            << s.bucket_metadata_heap.current_fence_image_requested_bytes
            << " bucket_metadata_fence_image_usable_bytes="
            << s.bucket_metadata_heap.current_fence_image_usable_bytes
            << " bucket_metadata_fence_image_allocation_bytes="
            << s.bucket_metadata_heap.current_fence_image_chunk_bytes
            << " bucket_metadata_unique_fence_images="
            << s.bucket_metadata_heap.current_fence_images
            << " bucket_metadata_malloc_pair_stable="
            << (s.bucket_metadata_malloc_pair_stable ? 1 : 0)
            << " trlmap_rinne_rss_bytes=" << s.routing.rinne_rss_bytes
            << " trlmap_chunk_segment_requested_bytes="
            << s.routing.chunk_segment_requested_bytes
            << " trlmap_chunk_segment_allocation_bytes="
            << s.routing.chunk_segment_allocation_bytes
            << " trlmap_chunk_segment_allocator_overhead_bytes="
            << s.routing.chunk_segment_allocator_overhead_bytes
            << " trlmap_chunk_directory_allocation_bytes="
            << s.routing.chunk_directory_allocation_bytes
            << " trlmap_lock_allocation_bytes="
            << s.routing.lock_allocation_bytes
            << " trlmap_migration_authority_allocation_bytes="
            << s.routing.migration_authority_allocation_bytes
            << " trlmap_migration_retirement_allocation_bytes="
            << s.routing.migration_retirement_allocation_bytes
            << " trlmap_migration_old_segments_detached="
            << s.routing.migration_old_segments_detached
            << " trlmap_migration_old_segment_bytes_detached="
            << s.routing.migration_old_segment_bytes_detached
            << " trlmap_topology_malloc_allocation_bytes="
            << s.routing.topology_malloc_allocation_bytes
            << " trlmap_topology_allocation_bytes="
            << s.routing.topology_allocation_bytes
            << " trlmap_route_scratch_reserved_bytes="
            << s.routing.route_scratch_reserved_bytes
            << " trlmap_route_scratch_reserved_peak_bytes="
            << s.routing.route_scratch_reserved_peak_bytes
            << " trlmap_route_map_debt_reserved_bytes="
            << s.routing.route_map_debt_reserved_bytes
            << " trlmap_route_map_debt_reserved_peak_bytes="
            << s.routing.route_map_debt_reserved_peak_bytes
            << " trlmap_route_map_transient_reserved_bytes="
            << s.routing.route_map_transient_reserved_bytes
            << " trlmap_route_map_transient_reserved_peak_bytes="
            << s.routing.route_map_transient_reserved_peak_bytes
            << " trlmap_route_gate_reserved_bytes="
            << s.routing.route_gate_reserved_bytes
            << " trlmap_route_gate_reserved_peak_bytes="
            << s.routing.route_gate_reserved_peak_bytes
            << " trlmap_route_memory_stable="
            << (s.routing.route_memory_stable ? 1 : 0)
            << " trlmap_bucket_metadata_stable="
            << (s.routing.bucket_metadata_stable ? 1 : 0)
            << " trlmap_run_metadata_io_stable="
            << (s.routing.run_metadata_io_stable ? 1 : 0)
            << " trlmap_accounted_bytes=" << s.routing.accounted_bytes
            << " trlmap_accounted_bytes_with_fences="
            << s.routing.accounted_bytes_with_fences
            << " trlmap_physical_routes=" << s.routing.physical_routes
            << std::setprecision(12)
            << " trlmap_bpe_physical="
            << bits_per_route(s.routing.accounted_bytes)
            << " fence_bpe_physical="
            << bits_per_route(
                   s.routing.bucket_metadata_allocation_bytes +
                   s.routing.run_metadata_io_allocation_bytes)
            << " logical_fence_bits_per_route="
            << bits_per_route(s.fences.total)
            << " trlmap_bpe_with_fences="
            << bits_per_route(s.routing.accounted_bytes_with_fences)
            << " trlmap_bpe_numerator=rinne-resident-rss+topology-physical-footprint+route-scratch-reserved"
            << " trlmap_allin_bpe_numerator=route-numerator+bucket-metadata-malloc-chunk-footprint+run-metadata-io-malloc-chunk-footprint"
            << " trlmap_map_reservations_in_numerator=0"
            << " logical_memtable_bytes="
            << (s.memtables.active.TotalAllocated() +
                s.memtables.immutable.TotalAllocated() +
                s.memtables.pooled.TotalAllocated() +
                s.memtables.recycled_slab_bytes)
            << " rinne_active_slab_bytes=" << s.rinne.active_slab_bytes
            << " rinne_ghost_slab_bytes=" << s.rinne.ghost_slab_bytes
            << " rinne_hte_highwater_bytes="
            << s.rinne.handle_table_highwater_bytes
            << " rinne_handle_live=" << s.rinne.handle_live
            << " rinne_handle_peak_live=" << s.rinne.handle_peak_live
            << " malloc_inuse=" << s.malloc_inuse
            << " malloc_free=" << s.malloc_free
            << " malloc_attributed_chunk_bytes="
            << s.malloc_attributed_chunk_bytes
            << " route_direct_scratch_heap_chunk_bytes="
            << s.tracked_heap.Get(
                   axiom::TrackedHeapTag::kRouteDirectScratch)
                   .current_chunk_bytes
            << " route_producer_staging_heap_chunk_bytes="
            << s.tracked_heap.Get(
                   axiom::TrackedHeapTag::kRouteProducerStaging)
                   .current_chunk_bytes
            << " run_metadata_io_heap_chunk_bytes="
            << s.tracked_heap.Get(
                   axiom::TrackedHeapTag::kRunMetadataIo)
                   .current_chunk_bytes
            << " malloc_attribution_pair_stable="
            << (s.malloc_attribution_pair_stable ? 1 : 0)
            << " malloc_inuse_residual_after_attributed_chunks="
            << s.malloc_inuse_residual_after_attributed_chunks
            << " malloc_mmap=" << s.malloc_mmap
            << " malloc_mmap_count=" << s.malloc_mmap_count
            << " malloc_arena_vma_gap_bytes="
            << s.malloc_arena_vma_gap
            << " malloc_arena_vma_exact="
            << (s.malloc_arena_vma_exact ? 1 : 0) << '\n';
}

}  // namespace

struct AxiomMemoryLedger::Impl {
  bool enabled = false;
  bool resident_only = true;
  uint64_t interval_ms = 0;
  uint64_t bpe_entry_floor = 1;
  uint64_t sequence = 0;
  std::chrono::steady_clock::time_point started;
  std::chrono::steady_clock::time_point next_sample;
  std::ofstream output;
  std::string path;
  LedgerSnapshot peak;
  LedgerSnapshot trlmap_peak;
  LedgerSnapshot trlmap_bpe_worst;
  LedgerSnapshot foreground;
  LedgerSnapshot settled;

  LedgerSnapshot Take(
      axiom::Database* db, const char* label,
      const axiom::ProcessMemorySnapshot* supplied_process_memory) {
    const auto capture_started = std::chrono::steady_clock::now();
    LedgerSnapshot sample;
    sample.sequence = sequence++;
    sample.unix_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
    sample.elapsed_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            capture_started - started).count());
    sample.label = label ? label : "sample";
    sample.proc_before = ReadProcStats();

    sample.memtables = db->GetMemtableMemoryStats();
    sample.pipeline = db->GetMemtablePipelineStats();
    const auto route_memory_before = db->GetRouteTransientMemoryStats();
    const auto fences_before = db->GetFenceMemory();
    const auto bucket_metadata_before =
        axiom::GetBucketMetadataHeapStats();
    const auto tracked_heap_capture_before =
        axiom::GetTrackedHeapSnapshot();
    if (const auto* trl = db->GetTRLMap()) {
      const auto memory = trl->GetMemoryBreakdown();
      sample.routing.entries = memory.entries;
      sample.routing.physical_routes =
          memory.entries > memory.duplicate_entries
              ? memory.entries - memory.duplicate_entries : memory.entries;
      sample.routing.duplicate_entries = memory.duplicate_entries;
      sample.routing.staging_entries = memory.staging_entries;
      sample.routing.retiring_entries = memory.retiring_entries;
      sample.routing.buffer_used_bytes = memory.buffer_used_bytes;
      sample.routing.buffer_cap_bytes = memory.buffer_cap_bytes;
      sample.routing.staging_buffer_cap_bytes =
          memory.staging_buffer_cap_bytes;
      sample.routing.table_bytes = memory.table_bytes;
      sample.routing.main_table_bytes = memory.main_table_bytes;
      sample.routing.staging_table_bytes = memory.staging_table_bytes;
      sample.routing.empty_table_bytes = memory.empty_table_bytes;
      sample.routing.segment_slack_bytes = memory.seg_slack_bytes;
      sample.routing.lock_bytes = memory.lock_bytes;
      sample.routing.chunk_segment_requested_bytes =
          memory.chunk_segment_requested_bytes;
      sample.routing.chunk_segment_allocation_bytes =
          memory.chunk_segment_allocation_bytes;
      sample.routing.chunk_segment_allocator_overhead_bytes =
          memory.chunk_segment_allocator_overhead_bytes;
      sample.routing.chunk_directory_requested_bytes =
          memory.chunk_directory_requested_bytes;
      sample.routing.chunk_directory_allocation_bytes =
          memory.chunk_directory_allocation_bytes;
      sample.routing.chunk_directory_allocator_overhead_bytes =
          memory.chunk_directory_allocator_overhead_bytes;
      sample.routing.lock_allocation_bytes = memory.lock_allocation_bytes;
      sample.routing.lock_allocator_overhead_bytes =
          memory.lock_allocator_overhead_bytes;
      sample.routing.migration_authority_requested_bytes =
          memory.migration_authority_requested_bytes;
      sample.routing.migration_authority_allocation_bytes =
          memory.migration_authority_allocation_bytes;
      sample.routing.migration_authority_allocator_overhead_bytes =
          memory.migration_authority_allocator_overhead_bytes;
      sample.routing.migration_retirement_requested_bytes =
          memory.migration_retirement_requested_bytes;
      sample.routing.migration_retirement_allocation_bytes =
          memory.migration_retirement_allocation_bytes;
      sample.routing.migration_retirement_allocator_overhead_bytes =
          memory.migration_retirement_allocator_overhead_bytes;
      sample.routing.migration_old_segments_detached =
          memory.migration_old_segments_detached;
      sample.routing.migration_old_segment_bytes_detached =
          memory.migration_old_segment_bytes_detached;
      sample.routing.topology_malloc_allocation_bytes =
          memory.topology_malloc_allocation_bytes;
      sample.routing.topology_allocation_bytes =
          memory.topology_allocation_bytes;
      sample.routing.migration_flips = memory.mig_flips_walk;
      sample.routing.migrating = memory.migrating;
      sample.routing.bytes = memory.buffer_cap_bytes + memory.table_bytes +
                             memory.seg_slack_bytes + memory.lock_bytes;
    }
    sample.fences = db->GetFenceMemory();
    sample.routing.fence_stable = SameFences(fences_before, sample.fences);
    sample.routing.bytes_with_fences =
        sample.routing.bytes + sample.fences.total;
    rinne_get_memory_stats(&sample.rinne);
    sample.process = supplied_process_memory != nullptr
        ? *supplied_process_memory
        : (resident_only ? axiom::ReadProcessMemoryResidentSnapshot()
                         : axiom::ReadProcessMemorySnapshot());
#if defined(__GLIBC__)
    // Pair the process-wide glibc counters with every allocation-side counter
    // across one mutation-free interval. This makes the subtraction an
    // actual same-state ledger instead of a merge of observations separated
    // by the comparatively slow smaps walk.
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
      const auto before = axiom::GetBucketMetadataHeapStats();
      const auto tracked_before = axiom::GetTrackedHeapSnapshot();
      const auto malloc = mallinfo2();
      const auto tracked_after = axiom::GetTrackedHeapSnapshot();
      const auto after = axiom::GetBucketMetadataHeapStats();
      sample.bucket_metadata_heap = after;
      sample.tracked_heap = tracked_after;
      sample.malloc_arena = malloc.arena;
      sample.malloc_mmap = malloc.hblkhd;
      sample.malloc_mmap_count = malloc.hblks;
      sample.malloc_inuse = malloc.uordblks;
      sample.malloc_free = malloc.fordblks;
      sample.bucket_metadata_malloc_pair_stable =
          SameBucketMetadataHeapState(before, after);
      sample.tracked_heap_malloc_pair_stable =
          SameTrackedHeapState(tracked_before, tracked_after);
      sample.malloc_attribution_pair_stable =
          sample.bucket_metadata_malloc_pair_stable &&
          sample.tracked_heap_malloc_pair_stable;
      if (sample.malloc_attribution_pair_stable) break;
    }
    sample.malloc_arena_vma_gap = SignedDifference(
        sample.process.GlibcArenaTotal().virtual_kib * 1024,
        sample.malloc_arena);
    sample.malloc_arena_vma_exact = sample.malloc_arena_vma_gap == 0;
#else
    sample.bucket_metadata_heap = axiom::GetBucketMetadataHeapStats();
    sample.tracked_heap = axiom::GetTrackedHeapSnapshot();
    if (sample.process.glibc_counters_valid) {
      sample.malloc_arena = sample.process.glibc_arena_bytes;
      sample.malloc_mmap = sample.process.glibc_mmap_bytes;
      sample.malloc_mmap_count = sample.process.glibc_mmap_count;
      sample.malloc_inuse = sample.process.glibc_inuse_bytes;
      sample.malloc_free = sample.process.glibc_free_bytes;
      sample.malloc_arena_vma_gap =
          sample.process.glibc_arena_vma_gap_bytes;
      sample.malloc_arena_vma_exact =
          sample.process.glibc_arena_vma_exact;
    }
#endif
    sample.routing.bucket_metadata_stable =
        SameBucketMetadataHeapState(bucket_metadata_before,
                                    sample.bucket_metadata_heap);
    sample.routing.run_metadata_io_stable =
        SameTrackedHeapAllocationState(
        tracked_heap_capture_before.Get(
            axiom::TrackedHeapTag::kRunMetadataIo),
        sample.tracked_heap.Get(axiom::TrackedHeapTag::kRunMetadataIo));
    const auto route_memory_after = db->GetRouteTransientMemoryStats();
    sample.routing.route_memory_stable =
        route_memory_before.sequence == route_memory_after.sequence;
    sample.routing.route_memory_sequence = route_memory_after.sequence;
    sample.routing.route_scratch_reserved_bytes =
        route_memory_after.scratch_reserved_live_bytes;
    sample.routing.route_scratch_reserved_peak_bytes =
        route_memory_after.scratch_reserved_peak_bytes;
    sample.routing.route_map_debt_reserved_bytes =
        route_memory_after.map_debt_reserved_live_bytes;
    sample.routing.route_map_debt_reserved_peak_bytes =
        route_memory_after.map_debt_reserved_peak_bytes;
    sample.routing.route_map_transient_reserved_bytes =
        route_memory_after.map_transient_reserved_live_bytes;
    sample.routing.route_map_transient_reserved_peak_bytes =
        route_memory_after.map_transient_reserved_peak_bytes;
    sample.routing.route_gate_reserved_bytes =
        route_memory_after.gate_reserved_live_bytes;
    sample.routing.route_gate_reserved_peak_bytes =
        route_memory_after.gate_reserved_peak_bytes;
    sample.routing.rinne_rss_bytes =
        sample.process.RinneTotal().rss_kib * 1024;
    sample.routing.accounted_bytes = sample.routing.rinne_rss_bytes +
        sample.routing.topology_allocation_bytes +
        sample.routing.route_scratch_reserved_bytes;
    sample.routing.bucket_metadata_allocation_bytes =
        sample.bucket_metadata_heap.current_chunk_bytes;
    sample.routing.run_metadata_io_allocation_bytes =
        sample.tracked_heap.Get(axiom::TrackedHeapTag::kRunMetadataIo)
            .current_chunk_bytes;
    sample.routing.accounted_bytes_with_fences =
        sample.routing.accounted_bytes +
        sample.routing.bucket_metadata_allocation_bytes +
        sample.routing.run_metadata_io_allocation_bytes;
    sample.malloc_attributed_chunk_bytes =
        sample.routing.topology_malloc_allocation_bytes +
        sample.bucket_metadata_heap.current_chunk_bytes +
        sample.tracked_heap.Total().current_chunk_bytes;
    sample.malloc_inuse_residual_after_attributed_chunks =
        SignedDifference(sample.malloc_inuse,
                         sample.malloc_attributed_chunk_bytes);
    sample.proc_after = ReadProcStats();
    sample.capture_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - capture_started).count());
    return sample;
  }

  void Record(LedgerSnapshot sample) {
    if (!sample.process.valid) return;
    if (output) {
      output << Row(sample) << '\n';
      output.flush();
    }
    if (sample.process.total.rss_kib > peak.process.total.rss_kib)
      peak = sample;
    if (sample.routing.migration_flips == 0 &&
        sample.routing.fence_stable &&
        sample.routing.bucket_metadata_stable &&
        sample.routing.run_metadata_io_stable &&
        sample.routing.route_memory_stable &&
        sample.routing.accounted_bytes_with_fences >
            trlmap_peak.routing.accounted_bytes_with_fences) {
      trlmap_peak = sample;
    }
    if (sample.routing.migration_flips == 0 &&
        sample.routing.fence_stable &&
        sample.routing.bucket_metadata_stable &&
        sample.routing.run_metadata_io_stable &&
        sample.routing.route_memory_stable &&
        sample.routing.physical_routes >= bpe_entry_floor) {
      const long double candidate =
          static_cast<long double>(
              sample.routing.accounted_bytes_with_fences) /
          sample.routing.physical_routes;
      const long double incumbent =
          trlmap_bpe_worst.routing.physical_routes == 0
              ? -1.0L
              : static_cast<long double>(
                    trlmap_bpe_worst.routing.accounted_bytes_with_fences) /
                    trlmap_bpe_worst.routing.physical_routes;
      if (candidate > incumbent) trlmap_bpe_worst = sample;
    }
    if (sample.label == "foreground-end") foreground = sample;
    if (sample.label == "settled") settled = sample;
  }
};

AxiomMemoryLedger::AxiomMemoryLedger() : impl_(std::make_unique<Impl>()) {}
AxiomMemoryLedger::~AxiomMemoryLedger() = default;

void AxiomMemoryLedger::Start(const std::string& path, uint64_t interval_ms,
                              uint64_t record_count, bool resident_only) {
  impl_ = std::make_unique<Impl>();
  impl_->enabled = interval_ms != 0;
  impl_->resident_only = resident_only;
  impl_->interval_ms = interval_ms;
  // Match the routing SEG extrema: preserve the complete sparse prefix in the
  // sample stream, but do not let seed geometry define the named BPE worst.
  impl_->bpe_entry_floor = std::max<uint64_t>(1, record_count / 10);
  impl_->path = path;
  impl_->started = std::chrono::steady_clock::now();
  impl_->next_sample = impl_->started;
  if (!impl_->enabled) return;
  if (!path.empty()) {
    impl_->output.open(path, std::ios::out | std::ios::trunc);
    if (impl_->output) {
      impl_->output << Header() << '\n';
      impl_->output.flush();
    } else {
      std::cerr << "[axiom-memory-ledger] warning=cannot-open path=" << path
                << '\n';
    }
  }
  std::cerr << "[axiom-memory-ledger] state=started interval_ms="
            << interval_ms << " path=" << (path.empty() ? "log-only" : path)
            << " physical_source=" << (resident_only ? "pagemap-scan" : "smaps")
            << " format=tsv-v2-residency-source logical_overlap=reported-not-summed"
            << " trlmap_bpe_numerator=rinne-resident-rss+topology-physical-footprint+route-scratch-reserved"
            << " trlmap_allin_bpe_numerator=route-numerator+bucket-metadata-malloc-chunk-footprint+run-metadata-io-malloc-chunk-footprint"
            << " map_reservations=diagnostic-already-in-rinne-rss"
            << " trlmap_bpe_floor_routes=" << impl_->bpe_entry_floor << '\n';
}

void AxiomMemoryLedger::MaybeCapture(
    axiom::Database* db,
    const axiom::ProcessMemorySnapshot* process_memory) {
  if (!impl_->enabled || db == nullptr) return;
  const auto now = std::chrono::steady_clock::now();
  if (now < impl_->next_sample) return;
  impl_->Record(impl_->Take(db, "periodic", process_memory));
  impl_->next_sample = now + std::chrono::milliseconds(impl_->interval_ms);
}

void AxiomMemoryLedger::Capture(
    axiom::Database* db, const char* label,
    const axiom::ProcessMemorySnapshot* process_memory) {
  if (!impl_->enabled || db == nullptr) return;
  impl_->Record(impl_->Take(db, label, process_memory));
}

void AxiomMemoryLedger::PrintAndClose() {
  if (!impl_->enabled) return;
  if (impl_->output) {
    impl_->output.flush();
    impl_->output.close();
  }
  PrintSnapshot("[axiom-memory-ledger-peak]", impl_->peak);
  PrintSnapshot("[axiom-trlmap-accounted-peak]", impl_->trlmap_peak);
  PrintSnapshot("[axiom-trlmap-bpe-worst]", impl_->trlmap_bpe_worst);
  PrintSnapshot("[axiom-memory-ledger-foreground]", impl_->foreground);
  PrintSnapshot("[axiom-memory-ledger-settled]", impl_->settled);
  std::cerr << "[axiom-memory-ledger] state=complete samples="
            << impl_->sequence << " path="
            << (impl_->path.empty() ? "log-only" : impl_->path) << '\n';
}

bool AxiomMemoryLedger::enabled() const { return impl_->enabled; }

}  // namespace ycsbc
