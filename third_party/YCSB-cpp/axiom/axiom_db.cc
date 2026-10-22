#include "axiom_db.h"

#include "core/db_factory.h"
#include "core/core_workload.h"
#include "heap_accounting.h"
#include "io_account.h"
#include "memory_ledger.h"
#include "process_memory.h"
#include "phase_trace.h"
#include "rinne_rt.h"
#include "vma_name.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <fstream>
#include <malloc.h>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using Props = ycsbc::utils::Properties;

struct RoutingPeak {
  uint64_t bytes = 0;
  uint64_t rinne_rss_bytes = 0;
  uint64_t topology_allocation_bytes = 0;
  uint64_t topology_malloc_allocation_bytes = 0;
  uint64_t route_scratch_reserved_bytes = 0;
  uint64_t route_scratch_reserved_peak_bytes = 0;
  uint64_t route_map_debt_reserved_bytes = 0;
  uint64_t route_map_debt_reserved_peak_bytes = 0;
  uint64_t route_map_transient_reserved_bytes = 0;
  uint64_t route_map_transient_reserved_peak_bytes = 0;
  uint64_t route_gate_reserved_bytes = 0;
  uint64_t route_gate_reserved_peak_bytes = 0;
  uint64_t chunk_segment_requested_bytes = 0;
  uint64_t chunk_segment_allocation_bytes = 0;
  uint64_t chunk_segment_allocator_overhead_bytes = 0;
  uint64_t chunk_directory_requested_bytes = 0;
  uint64_t chunk_directory_allocation_bytes = 0;
  uint64_t chunk_directory_allocator_overhead_bytes = 0;
  uint64_t lock_requested_bytes = 0;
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
  uint64_t logical_capacity_bytes = 0;
  axiom::Database::FenceMemory fences;
  axiom::BucketMetadataHeapStats bucket_metadata_heap;
  uint64_t run_metadata_io_allocation_bytes = 0;
  uint64_t bytes_with_fences = 0;
  uint64_t entries = 0;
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
  uint64_t seg_slack_bytes = 0;
  uint64_t lock_bytes = 0;
  uint64_t attached_segs = 0;
  uint64_t useful_segs = 0;
  uint64_t seg_bytes = 0;
  uint64_t seg_allocs = 0;
  uint64_t seg_frees = 0;
  uint64_t layout_rebuilds = 0;
  uint64_t release_calls = 0;
  uint64_t release_skipped = 0;
  uint64_t lazy_widen_drain_limit_bytes = 0;
  uint64_t lazy_widen_drain_peak_bytes = 0;
  uint64_t lazy_widen_drain_max_parent_bytes = 0;
  uint64_t lazy_widen_drain_deferrals = 0;
  double logical_capacity_bits_per_route = 0.0;
  double fence_bits_per_route = 0.0;
  double logical_fence_bits_per_route = 0.0;
  double logical_capacity_with_fences_bits_per_route = 0.0;
  double bpe = 0.0;
  double bpe_with_fences = 0.0;
  bool physical_accounting_valid = false;
  axiom::ProcessMemorySource memory_source = axiom::ProcessMemorySource::kUnavailable;
  uint64_t memory_capture_us = 0;
  uint64_t resident_scan_calls = 0;
  uint64_t resident_scan_max_ns = 0;
  bool migrating = false;
};

struct RoutingSample {
  uint64_t sequence = 0;
  uint64_t unix_ms = 0;
  uint64_t elapsed_ms = 0;
  uint64_t migration_flips_during_walk = 0;
  bool fence_accounting_stable = false;
  bool bucket_metadata_accounting_stable = false;
  bool run_metadata_io_accounting_stable = false;
  bool route_memory_accounting_stable = false;
  uint64_t route_memory_sequence = 0;
  RoutingPeak memory;
};

void PrintRoutingPeak(const char* label, const RoutingPeak& peak);

std::atomic<bool> routing_sampler_stop{true};
std::thread routing_sampler;
RoutingPeak routing_byte_peak;
RoutingPeak routing_bpe_worst;
RoutingPeak routing_allin_byte_peak;
RoutingPeak routing_allin_bpe_worst;
uint64_t routing_sample_entry_floor = 0;
std::chrono::steady_clock::time_point routing_sampler_started;
std::vector<RoutingSample> routing_samples;
std::string routing_samples_path;
std::ofstream routing_samples_out;
ycsbc::AxiomMemoryLedger memory_ledger;
bool resident_memory_sampling = true;

constexpr const char* kRoutingSamplesHeader =
    "sequence\tunix_ms\telapsed_ms\texact\tmigration_flips_during_walk\t"
    "fence_accounting_stable\tbucket_metadata_accounting_stable\t"
    "run_metadata_io_accounting_stable\t"
    "route_memory_accounting_stable\t"
    "route_memory_sequence\tphysical_accounting_valid\t"
    "bytes_without_fences\trinne_rss_bytes\ttopology_allocation_bytes\t"
    "topology_malloc_allocation_bytes\t"
    "route_scratch_reserved_bytes\troute_scratch_reserved_peak_bytes\t"
    "route_map_debt_reserved_bytes\troute_map_debt_reserved_peak_bytes\t"
    "route_map_transient_reserved_bytes\t"
    "route_map_transient_reserved_peak_bytes\t"
    "route_gate_reserved_bytes\troute_gate_reserved_peak_bytes\t"
    "chunk_segment_requested_bytes\tchunk_segment_allocation_bytes\t"
    "chunk_segment_allocator_overhead_bytes\t"
    "chunk_directory_requested_bytes\tchunk_directory_allocation_bytes\t"
    "chunk_directory_allocator_overhead_bytes\tlock_requested_bytes\t"
    "lock_allocation_bytes\tlock_allocator_overhead_bytes\t"
    "migration_authority_requested_bytes\t"
    "migration_authority_allocation_bytes\t"
    "migration_authority_allocator_overhead_bytes\t"
    "migration_retirement_requested_bytes\t"
    "migration_retirement_allocation_bytes\t"
    "migration_retirement_allocator_overhead_bytes\t"
    "migration_old_segments_detached\t"
    "migration_old_segment_bytes_detached\tlogical_capacity_bytes\t"
    "logical_fence_bytes\t"
    "fence_encoded_bytes\tfence_overhead_bytes\tfence_inter_chunk_bytes\t"
    "fence_pointer_bytes\tfence_bitmap_bytes\tfence_sstable_id_bytes\t"
    "fence_chunk_struct_bytes\tfence_chunks\tfence_buckets\t"
    "bucket_metadata_requested_bytes\tbucket_metadata_usable_bytes\t"
    "bucket_metadata_allocation_bytes\tbucket_metadata_allocations\t"
    "bucket_metadata_fence_image_requested_bytes\t"
    "bucket_metadata_fence_image_usable_bytes\t"
    "bucket_metadata_fence_image_allocation_bytes\t"
    "bucket_metadata_unique_fence_images\t"
    "run_metadata_io_allocation_bytes\t"
    "bytes_with_fences\tentries\taccounting_entries\tduplicate_entries\t"
    "staging_entries\tretiring_entries\tbuffer_used_bytes\t"
    "buffer_cap_bytes\tstaging_buffer_cap_bytes\ttable_bytes\t"
    "main_table_bytes\tstaging_table_bytes\tempty_table_bytes\t"
    "segment_slack_bytes\tlock_bytes\tattached_segments\tuseful_segments\t"
    "segment_bytes\tsegment_allocs\tsegment_frees\tlayout_rebuilds\t"
    "release_calls\trelease_skipped\t"
    "lazy_widen_drain_limit_bytes\tlazy_widen_drain_peak_bytes\t"
    "lazy_widen_drain_max_parent_bytes\tlazy_widen_drain_deferrals\t"
    "bpe_without_fences\t"
    "fence_bpe_physical\tbpe_with_fences\t"
    "logical_capacity_bits_per_route\t"
    "logical_fence_bits_per_route\t"
    "logical_capacity_with_fences_bits_per_route\tmigrating\tmemory_source\t"
    "memory_capture_us\tresident_scan_calls\tresident_scan_max_ns";

struct MemoryPeak {
  uint64_t rss_kib = 0;
  uint64_t anon_kib = 0;
  axiom::Database::MemtableMemoryStats memtables;
  axiom::Database::FenceMemory fences;
  uint64_t routing_bytes = 0;
  uint64_t routing_topology_allocation_bytes = 0;
  uint64_t routing_topology_malloc_allocation_bytes = 0;
  uint64_t route_scratch_reserved_bytes = 0;
  uint64_t physical_routes = 0;
  size_t malloc_arena = 0;
  size_t malloc_mmap = 0;
  size_t malloc_inuse = 0;
  size_t malloc_free = 0;
  axiom::BucketMetadataHeapStats bucket_metadata_heap;
  axiom::TrackedHeapSnapshot tracked_heap;
  bool bucket_metadata_malloc_pair_stable = false;
  bool tracked_heap_malloc_pair_stable = false;
  bool malloc_attribution_pair_stable = false;
  rinne_memory_stats rinne{};
};
MemoryPeak memory_peak;

uint64_t ProcStatusKib(const char* field) {
  std::ifstream in("/proc/self/status");
  std::string line;
  const std::string prefix = std::string(field) + ":";
  while (std::getline(in, line)) {
    if (line.rfind(prefix, 0) != 0) continue;
    uint64_t value = 0;
    for (char c : line) {
      if (c >= '0' && c <= '9') value = value * 10 + static_cast<unsigned>(c - '0');
    }
    return value;
  }
  return 0;
}

void CaptureMemoryPeak(axiom::Database* db) {
  const uint64_t rss_kib = ProcStatusKib("VmRSS");
  if (rss_kib <= memory_peak.rss_kib) return;
  MemoryPeak sample;
  sample.rss_kib = rss_kib;
  sample.anon_kib = ProcStatusKib("RssAnon");
  sample.memtables = db->GetMemtableMemoryStats();
  sample.fences = db->GetFenceMemory();
  if (const auto* trl = db->GetTRLMap()) {
    const auto mb = trl->GetMemoryBreakdown();
    sample.routing_bytes = mb.buffer_cap_bytes + mb.table_bytes +
                           mb.seg_slack_bytes + mb.lock_bytes;
    sample.routing_topology_allocation_bytes = mb.topology_allocation_bytes;
    sample.routing_topology_malloc_allocation_bytes =
        mb.topology_malloc_allocation_bytes;
    sample.physical_routes = mb.entries > mb.duplicate_entries
        ? mb.entries - mb.duplicate_entries : mb.entries;
  }
  sample.route_scratch_reserved_bytes =
      db->GetRouteTransientMemoryStats().scratch_reserved_live_bytes;
#if defined(__GLIBC__)
  for (unsigned attempt = 0; attempt < 8; ++attempt) {
    const auto before = axiom::GetBucketMetadataHeapStats();
    const auto tracked_before = axiom::GetTrackedHeapSnapshot();
    const auto mi = mallinfo2();
    const auto tracked_after = axiom::GetTrackedHeapSnapshot();
    const auto after = axiom::GetBucketMetadataHeapStats();
    sample.bucket_metadata_heap = after;
    sample.tracked_heap = tracked_after;
    sample.malloc_arena = mi.arena;
    sample.malloc_mmap = mi.hblkhd;
    sample.malloc_inuse = mi.uordblks;
    sample.malloc_free = mi.fordblks;
    sample.bucket_metadata_malloc_pair_stable =
        before.current_requested_bytes == after.current_requested_bytes &&
        before.current_usable_bytes == after.current_usable_bytes &&
        before.current_chunk_bytes == after.current_chunk_bytes &&
        before.current_allocations == after.current_allocations &&
        before.allocation_calls == after.allocation_calls &&
        before.deallocation_calls == after.deallocation_calls &&
        before.current_fence_image_requested_bytes ==
            after.current_fence_image_requested_bytes &&
        before.current_fence_image_usable_bytes ==
            after.current_fence_image_usable_bytes &&
        before.current_fence_image_chunk_bytes ==
            after.current_fence_image_chunk_bytes &&
        before.current_fence_images == after.current_fence_images &&
        before.fence_image_allocation_calls ==
            after.fence_image_allocation_calls &&
        before.fence_image_deallocation_calls ==
            after.fence_image_deallocation_calls;
    sample.tracked_heap_malloc_pair_stable =
        tracked_before.sequence == tracked_after.sequence;
    sample.malloc_attribution_pair_stable =
        sample.bucket_metadata_malloc_pair_stable &&
        sample.tracked_heap_malloc_pair_stable;
    if (sample.malloc_attribution_pair_stable) break;
  }
#else
  sample.bucket_metadata_heap = axiom::GetBucketMetadataHeapStats();
  sample.tracked_heap = axiom::GetTrackedHeapSnapshot();
#endif
  rinne_get_memory_stats(&sample.rinne);
  memory_peak = sample;
}

void PrintMemoryPeak() {
  const auto& m = memory_peak.memtables;
  const auto tracked_total = memory_peak.tracked_heap.Total();
  const auto& route_direct = memory_peak.tracked_heap.Get(
      axiom::TrackedHeapTag::kRouteDirectScratch);
  const auto& route_staging = memory_peak.tracked_heap.Get(
      axiom::TrackedHeapTag::kRouteProducerStaging);
  const auto& run_metadata = memory_peak.tracked_heap.Get(
      axiom::TrackedHeapTag::kRunMetadataIo);
  const uint64_t attributed_chunk_bytes =
      memory_peak.routing_topology_malloc_allocation_bytes +
      memory_peak.bucket_metadata_heap.current_chunk_bytes +
      tracked_total.current_chunk_bytes;
  std::cerr << "[axiom-rss-peak] rss_kib=" << memory_peak.rss_kib
            << " anon_kib=" << memory_peak.anon_kib
            << " active_total=" << m.active.TotalAllocated()
            << " active_budgeted=" << m.active.BudgetedBytes()
            << " active_snapshot_reserve="
            << m.active.flush_snapshot_reservation
            << " active_arena=" << m.active.arena_allocated
            << " active_records=" << m.active.record_blocks
            << " active_slots=" << m.active.slot_array
            << " immutable_total=" << m.immutable.TotalAllocated()
            << " immutable_budgeted=" << m.immutable.BudgetedBytes()
            << " immutable_snapshot_reserve="
            << m.immutable.flush_snapshot_reservation
            << " immutable_arena=" << m.immutable.arena_allocated
            << " immutable_records=" << m.immutable.record_blocks
            << " immutable_slots=" << m.immutable.slot_array
            << " pooled_objects=" << m.pooled.objects
            << " pooled_total=" << m.pooled.TotalAllocated()
            << " pooled_arena=" << m.pooled.arena_allocated
            << " pooled_records=" << m.pooled.record_blocks
            << " pooled_slots=" << m.pooled.slot_array
            << " recycled_slabs=" << m.recycled_slab_bytes
            << " logical_routing_bytes=" << memory_peak.routing_bytes
            << " routing_topology_allocation_bytes="
            << memory_peak.routing_topology_allocation_bytes
            << " routing_topology_malloc_allocation_bytes="
            << memory_peak.routing_topology_malloc_allocation_bytes
            << " route_scratch_reserved_bytes="
            << memory_peak.route_scratch_reserved_bytes
            << " logical_fence_bytes=" << memory_peak.fences.total
            << " logical_bytes_with_fences="
            << memory_peak.routing_bytes + memory_peak.fences.total
            << " physical_routes=" << memory_peak.physical_routes
            << " logical_capacity_bits_per_route="
            << (memory_peak.physical_routes
                    ? 8.0 * static_cast<double>(memory_peak.routing_bytes) /
                          memory_peak.physical_routes
                    : 0.0)
            << " logical_fence_bits_per_route="
            << (memory_peak.physical_routes
                    ? 8.0 * static_cast<double>(memory_peak.fences.total) /
                          memory_peak.physical_routes
                    : 0.0)
            << " logical_capacity_with_fences_bits_per_route="
            << (memory_peak.physical_routes
                    ? 8.0 * static_cast<double>(
                          memory_peak.routing_bytes + memory_peak.fences.total) /
                          memory_peak.physical_routes
                    : 0.0)
            << " fence_encoded="
            << memory_peak.fences.compressed_chunk_seps
            << " fence_restart=" << memory_peak.fences.restart_chunk_seps
            << " fence_legacy=" << memory_peak.fences.legacy_chunk_seps
            << " fence_restart_chunks=" << memory_peak.fences.restart_chunks
            << " fence_legacy_chunks=" << memory_peak.fences.legacy_chunks
            << " malloc_arena=" << memory_peak.malloc_arena
            << " malloc_mmap=" << memory_peak.malloc_mmap
            << " malloc_inuse=" << memory_peak.malloc_inuse
            << " malloc_free=" << memory_peak.malloc_free
            << " bucket_metadata_heap_current_requested_bytes="
            << memory_peak.bucket_metadata_heap.current_requested_bytes
            << " bucket_metadata_heap_current_usable_bytes="
            << memory_peak.bucket_metadata_heap.current_usable_bytes
            << " bucket_metadata_heap_current_chunk_bytes="
            << memory_peak.bucket_metadata_heap.current_chunk_bytes
            << " bucket_metadata_heap_peak_chunk_bytes="
            << memory_peak.bucket_metadata_heap.peak_chunk_bytes
            << " bucket_metadata_heap_current_allocations="
            << memory_peak.bucket_metadata_heap.current_allocations
            << " bucket_metadata_fence_image_requested_bytes="
            << memory_peak.bucket_metadata_heap
                   .current_fence_image_requested_bytes
            << " bucket_metadata_fence_image_usable_bytes="
            << memory_peak.bucket_metadata_heap
                   .current_fence_image_usable_bytes
            << " bucket_metadata_fence_image_allocation_bytes="
            << memory_peak.bucket_metadata_heap
                   .current_fence_image_chunk_bytes
            << " bucket_metadata_unique_fence_images="
            << memory_peak.bucket_metadata_heap.current_fence_images
            << " bucket_metadata_malloc_pair_stable="
            << (memory_peak.bucket_metadata_malloc_pair_stable ? 1 : 0)
            << " route_direct_scratch_heap_chunk_bytes="
            << route_direct.current_chunk_bytes
            << " route_producer_staging_heap_chunk_bytes="
            << route_staging.current_chunk_bytes
            << " run_metadata_io_heap_chunk_bytes="
            << run_metadata.current_chunk_bytes
            << " tracked_heap_total_chunk_bytes="
            << tracked_total.current_chunk_bytes
            << " malloc_attribution_pair_stable="
            << (memory_peak.malloc_attribution_pair_stable ? 1 : 0)
            << " malloc_attributed_chunk_bytes="
            << attributed_chunk_bytes
            << " malloc_inuse_residual_after_attributed_chunks="
            << static_cast<int64_t>(memory_peak.malloc_inuse) -
                   static_cast<int64_t>(attributed_chunk_bytes)
            << " rinne_active_slab_bytes="
            << memory_peak.rinne.active_slab_bytes
            << " rinne_ghost_slab_bytes="
            << memory_peak.rinne.ghost_slab_bytes
            << " rinne_recycled_slab_bytes="
            << memory_peak.rinne.recycled_slab_bytes
            << " rinne_hte_highwater_bytes="
            << memory_peak.rinne.handle_table_highwater_bytes
            << " rinne_handle_live=" << memory_peak.rinne.handle_live
            << " rinne_handle_peak_live="
            << memory_peak.rinne.handle_peak_live
            << " rinne_large_live_reserved_bytes="
            << memory_peak.rinne.large_live_reserved_bytes
            << " rinne_large_cached_reserved_bytes="
            << memory_peak.rinne.large_cached_reserved_bytes << '\n';

  const auto& fs = axiom::FenceFormatBuildStats();
  const uint64_t selected = fs.selected_bytes.load(std::memory_order_relaxed);
  std::cerr << "[axiom-fence-format] mode="
            << (axiom::RestartFenceEnabled() ? "restart" : "legacy")
            << " chunks="
            << fs.chunks_considered.load(std::memory_order_relaxed)
            << " restart_chunks="
            << fs.restart_selected.load(std::memory_order_relaxed)
            << " legacy_chunks="
            << fs.legacy_selected.load(std::memory_order_relaxed)
            << " restart_bytes="
            << fs.restart_bytes.load(std::memory_order_relaxed)
            << " legacy_bytes="
            << fs.legacy_bytes.load(std::memory_order_relaxed)
            << " selected_bytes=" << selected
            << " encode_failures="
            << fs.restart_encode_failures.load(std::memory_order_relaxed)
            << " oversize_aborts="
            << fs.restart_oversize_aborts.load(std::memory_order_relaxed)
            << " build_workspace_peak="
            << fs.build_workspace_peak.load(std::memory_order_relaxed)
            << '\n';
}

bool SameFenceAccounting(const axiom::Database::FenceMemory& a,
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
         a.chunk_structs == b.chunk_structs &&
         a.total == b.total && a.buckets == b.buckets;
}

bool SameBucketMetadataAccounting(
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

bool SameTrackedHeapAccounting(
    const axiom::TrackedHeapAllocationStats& a,
    const axiom::TrackedHeapAllocationStats& b) {
  return a.current_requested_bytes == b.current_requested_bytes &&
         a.current_usable_bytes == b.current_usable_bytes &&
         a.current_chunk_bytes == b.current_chunk_bytes &&
         a.current_allocations == b.current_allocations &&
         a.allocation_calls == b.allocation_calls &&
         a.deallocation_calls == b.deallocation_calls;
}

std::string RoutingSampleRow(const RoutingSample& record) {
  const RoutingPeak& s = record.memory;
  const uint64_t accounting_entries = s.entries > s.duplicate_entries
      ? s.entries - s.duplicate_entries : 0;
  std::ostringstream row;
  row << record.sequence << '\t' << record.unix_ms << '\t'
      << record.elapsed_ms << '\t'
      << (record.migration_flips_during_walk == 0 &&
                  record.fence_accounting_stable &&
                  record.bucket_metadata_accounting_stable &&
                  record.run_metadata_io_accounting_stable &&
                  record.route_memory_accounting_stable &&
                  s.physical_accounting_valid
              ? 1 : 0)
      << '\t' << record.migration_flips_during_walk << '\t'
      << (record.fence_accounting_stable ? 1 : 0) << '\t'
      << (record.bucket_metadata_accounting_stable ? 1 : 0) << '\t'
      << (record.run_metadata_io_accounting_stable ? 1 : 0) << '\t'
      << (record.route_memory_accounting_stable ? 1 : 0) << '\t'
      << record.route_memory_sequence << '\t'
      << (s.physical_accounting_valid ? 1 : 0) << '\t' << s.bytes << '\t'
      << s.rinne_rss_bytes << '\t' << s.topology_allocation_bytes << '\t'
      << s.topology_malloc_allocation_bytes << '\t'
      << s.route_scratch_reserved_bytes << '\t'
      << s.route_scratch_reserved_peak_bytes << '\t'
      << s.route_map_debt_reserved_bytes << '\t'
      << s.route_map_debt_reserved_peak_bytes << '\t'
      << s.route_map_transient_reserved_bytes << '\t'
      << s.route_map_transient_reserved_peak_bytes << '\t'
      << s.route_gate_reserved_bytes << '\t'
      << s.route_gate_reserved_peak_bytes << '\t'
      << s.chunk_segment_requested_bytes << '\t'
      << s.chunk_segment_allocation_bytes << '\t'
      << s.chunk_segment_allocator_overhead_bytes << '\t'
      << s.chunk_directory_requested_bytes << '\t'
      << s.chunk_directory_allocation_bytes << '\t'
      << s.chunk_directory_allocator_overhead_bytes << '\t'
      << s.lock_requested_bytes << '\t' << s.lock_allocation_bytes << '\t'
      << s.lock_allocator_overhead_bytes << '\t'
      << s.migration_authority_requested_bytes << '\t'
      << s.migration_authority_allocation_bytes << '\t'
      << s.migration_authority_allocator_overhead_bytes << '\t'
      << s.migration_retirement_requested_bytes << '\t'
      << s.migration_retirement_allocation_bytes << '\t'
      << s.migration_retirement_allocator_overhead_bytes << '\t'
      << s.migration_old_segments_detached << '\t'
      << s.migration_old_segment_bytes_detached << '\t'
      << s.logical_capacity_bytes << '\t'
      << s.fences.total << '\t' << s.fences.compressed_chunk_seps << '\t'
      << (s.fences.total >= s.fences.compressed_chunk_seps
              ? s.fences.total - s.fences.compressed_chunk_seps : 0)
      << '\t' << s.fences.inter_chunk_seps << '\t'
      << s.fences.fence_pointers_raw << '\t' << s.fences.valid_bitmaps << '\t'
      << s.fences.sstable_ids << '\t' << s.fences.chunk_structs << '\t'
      << s.fences.restart_chunks + s.fences.legacy_chunks << '\t'
      << s.fences.buckets << '\t'
      << s.bucket_metadata_heap.current_requested_bytes << '\t'
      << s.bucket_metadata_heap.current_usable_bytes << '\t'
      << s.bucket_metadata_heap.current_chunk_bytes << '\t'
      << s.bucket_metadata_heap.current_allocations << '\t'
      << s.bucket_metadata_heap.current_fence_image_requested_bytes << '\t'
      << s.bucket_metadata_heap.current_fence_image_usable_bytes << '\t'
      << s.bucket_metadata_heap.current_fence_image_chunk_bytes << '\t'
      << s.bucket_metadata_heap.current_fence_images << '\t'
      << s.run_metadata_io_allocation_bytes << '\t'
      << s.bytes_with_fences << '\t'
      << s.entries << '\t' << accounting_entries << '\t'
      << s.duplicate_entries << '\t' << s.staging_entries << '\t'
      << s.retiring_entries << '\t' << s.buffer_used_bytes << '\t'
      << s.buffer_cap_bytes << '\t' << s.staging_buffer_cap_bytes << '\t'
      << s.table_bytes << '\t' << s.main_table_bytes << '\t'
      << s.staging_table_bytes << '\t' << s.empty_table_bytes << '\t'
      << s.seg_slack_bytes << '\t' << s.lock_bytes << '\t'
      << s.attached_segs << '\t' << s.useful_segs << '\t' << s.seg_bytes
      << '\t' << s.seg_allocs << '\t' << s.seg_frees << '\t'
      << s.layout_rebuilds << '\t' << s.release_calls << '\t'
      << s.release_skipped << '\t'
      << s.lazy_widen_drain_limit_bytes << '\t'
      << s.lazy_widen_drain_peak_bytes << '\t'
      << s.lazy_widen_drain_max_parent_bytes << '\t'
      << s.lazy_widen_drain_deferrals << '\t' << std::setprecision(12)
      << s.bpe << '\t' << s.fence_bits_per_route << '\t'
      << s.bpe_with_fences << '\t'
      << s.logical_capacity_bits_per_route << '\t'
      << s.logical_fence_bits_per_route << '\t'
      << s.logical_capacity_with_fences_bits_per_route << '\t'
      << (s.migrating ? 1 : 0) << '\t'
      << axiom::ProcessMemorySourceName(s.memory_source) << '\t'
      << s.memory_capture_us << '\t' << s.resident_scan_calls << '\t'
      << s.resident_scan_max_ns;
  return row.str();
}

axiom::ProcessMemorySnapshot CaptureRoutingMemory(axiom::Database* db,
                                                 bool full_details = false) {
  auto* trl = db->GetTRLMap();
  if (!trl) return {};
  // Bracket the chunk walk and physical-residency sample with both
  // mutable external numerators. Only a stable pair may become an extrema:
  // this prevents combining a pre-transition route population with a
  // post-transition scratch reservation (or vice versa).
  const auto route_memory_before = db->GetRouteTransientMemoryStats();
  const auto fences_before = db->GetFenceMemory();
  const auto bucket_metadata_before =
      axiom::GetBucketMetadataHeapStats();
  const auto tracked_heap_before = axiom::GetTrackedHeapSnapshot();
  const auto mb = trl->GetMemoryBreakdown();
  // Whole-VMA smaps walks can hold mmap_lock for tens of milliseconds and
  // serialize every flush/compaction workspace allocation. The periodic
  // path bounds each page-table query; full smaps remains an explicit
  // diagnostic mode and the final, settled cross-check. Never substitute
  // logical allocator commitments for physical residency.
  const auto memory_capture_begin = std::chrono::steady_clock::now();
  const auto process_memory = resident_memory_sampling && !full_details
      ? axiom::ReadProcessMemoryResidentSnapshot()
      : axiom::ReadProcessMemorySnapshot();
  const auto memory_capture_us = std::chrono::duration_cast<std::chrono::microseconds>(
      std::chrono::steady_clock::now() - memory_capture_begin).count();
  const auto fences_after = db->GetFenceMemory();
  const auto bucket_metadata_after =
      axiom::GetBucketMetadataHeapStats();
  const auto tracked_heap_after = axiom::GetTrackedHeapSnapshot();
  const auto route_memory_after = db->GetRouteTransientMemoryStats();
  const bool fence_accounting_stable =
      SameFenceAccounting(fences_before, fences_after);
  const bool bucket_metadata_accounting_stable =
      SameBucketMetadataAccounting(bucket_metadata_before,
                                   bucket_metadata_after);
  const auto& run_metadata_io_before = tracked_heap_before.Get(
      axiom::TrackedHeapTag::kRunMetadataIo);
  const auto& run_metadata_io_after = tracked_heap_after.Get(
      axiom::TrackedHeapTag::kRunMetadataIo);
  const bool run_metadata_io_accounting_stable =
      SameTrackedHeapAccounting(run_metadata_io_before,
                                run_metadata_io_after);
  const bool route_memory_accounting_stable =
      route_memory_before.sequence == route_memory_after.sequence;
  const uint64_t accounting_entries = mb.entries > mb.duplicate_entries
      ? mb.entries - mb.duplicate_entries : 0;
  const uint64_t logical_capacity_bytes =
      mb.buffer_cap_bytes + mb.table_bytes
      + mb.seg_slack_bytes + mb.lock_bytes;
  const uint64_t rinne_rss_bytes =
      process_memory.RinneTotal().rss_kib * 1024;
  const bool route_sum_valid =
      mb.topology_allocation_bytes <= UINT64_MAX - rinne_rss_bytes &&
      route_memory_after.scratch_reserved_live_bytes <=
          UINT64_MAX - rinne_rss_bytes - mb.topology_allocation_bytes;
  const bool physical_accounting_valid =
      process_memory.valid && route_sum_valid;
  const uint64_t bytes = physical_accounting_valid
      ? rinne_rss_bytes + mb.topology_allocation_bytes +
            route_memory_after.scratch_reserved_live_bytes
      : 0;
  const uint64_t bucket_metadata_allocation_bytes =
      bucket_metadata_after.current_chunk_bytes;
  const uint64_t run_metadata_io_allocation_bytes =
      run_metadata_io_after.current_chunk_bytes;
  const bool allin_sum_valid = physical_accounting_valid &&
      bucket_metadata_allocation_bytes <= UINT64_MAX - bytes &&
      run_metadata_io_allocation_bytes <=
          UINT64_MAX - bytes - bucket_metadata_allocation_bytes;
  const uint64_t bytes_with_fences = allin_sum_valid
      ? bytes + bucket_metadata_allocation_bytes +
            run_metadata_io_allocation_bytes
      : 0;
  const double logical_capacity_bits_per_route = accounting_entries == 0 ? 0.0
      : 8.0 * static_cast<double>(logical_capacity_bytes) /
            accounting_entries;
  const double fence_bits_per_route = accounting_entries == 0 ? 0.0
      : 8.0 * static_cast<double>(
            bucket_metadata_allocation_bytes +
            run_metadata_io_allocation_bytes) / accounting_entries;
  const double logical_fence_bits_per_route = accounting_entries == 0 ? 0.0
      : 8.0 * static_cast<double>(fences_after.total) / accounting_entries;
  const double logical_capacity_with_fences_bits_per_route =
      accounting_entries == 0 ? 0.0
      : 8.0 * static_cast<double>(
            logical_capacity_bytes + fences_after.total) /
            accounting_entries;
  const double bpe = !physical_accounting_valid || accounting_entries == 0
      ? 0.0
      : 8.0 * static_cast<double>(bytes) / accounting_entries;
  const double bpe_with_fences =
      !allin_sum_valid || accounting_entries == 0 ? 0.0
      : 8.0 * static_cast<double>(bytes_with_fences) /
            accounting_entries;
  RoutingPeak sample;
  sample.memory_source = process_memory.source;
  sample.memory_capture_us = memory_capture_us;
  sample.resident_scan_calls = process_memory.resident_scan_calls;
  sample.resident_scan_max_ns = process_memory.resident_scan_max_ns;
  sample.bytes = bytes;
  sample.rinne_rss_bytes = rinne_rss_bytes;
  sample.topology_allocation_bytes = mb.topology_allocation_bytes;
  sample.topology_malloc_allocation_bytes =
      mb.topology_malloc_allocation_bytes;
  sample.route_scratch_reserved_bytes =
      route_memory_after.scratch_reserved_live_bytes;
  sample.route_scratch_reserved_peak_bytes =
      route_memory_after.scratch_reserved_peak_bytes;
  sample.route_map_debt_reserved_bytes =
      route_memory_after.map_debt_reserved_live_bytes;
  sample.route_map_debt_reserved_peak_bytes =
      route_memory_after.map_debt_reserved_peak_bytes;
  sample.route_map_transient_reserved_bytes =
      route_memory_after.map_transient_reserved_live_bytes;
  sample.route_map_transient_reserved_peak_bytes =
      route_memory_after.map_transient_reserved_peak_bytes;
  sample.route_gate_reserved_bytes =
      route_memory_after.gate_reserved_live_bytes;
  sample.route_gate_reserved_peak_bytes =
      route_memory_after.gate_reserved_peak_bytes;
  sample.chunk_segment_requested_bytes =
      mb.chunk_segment_requested_bytes;
  sample.chunk_segment_allocation_bytes =
      mb.chunk_segment_allocation_bytes;
  sample.chunk_segment_allocator_overhead_bytes =
      mb.chunk_segment_allocator_overhead_bytes;
  sample.chunk_directory_requested_bytes =
      mb.chunk_directory_requested_bytes;
  sample.chunk_directory_allocation_bytes =
      mb.chunk_directory_allocation_bytes;
  sample.chunk_directory_allocator_overhead_bytes =
      mb.chunk_directory_allocator_overhead_bytes;
  sample.lock_requested_bytes = mb.lock_bytes;
  sample.lock_allocation_bytes = mb.lock_allocation_bytes;
  sample.lock_allocator_overhead_bytes =
      mb.lock_allocator_overhead_bytes;
  sample.migration_authority_requested_bytes =
      mb.migration_authority_requested_bytes;
  sample.migration_authority_allocation_bytes =
      mb.migration_authority_allocation_bytes;
  sample.migration_authority_allocator_overhead_bytes =
      mb.migration_authority_allocator_overhead_bytes;
  sample.migration_retirement_requested_bytes =
      mb.migration_retirement_requested_bytes;
  sample.migration_retirement_allocation_bytes =
      mb.migration_retirement_allocation_bytes;
  sample.migration_retirement_allocator_overhead_bytes =
      mb.migration_retirement_allocator_overhead_bytes;
  sample.migration_old_segments_detached =
      mb.migration_old_segments_detached;
  sample.migration_old_segment_bytes_detached =
      mb.migration_old_segment_bytes_detached;
  sample.logical_capacity_bytes = logical_capacity_bytes;
  sample.fences = fences_after;
  sample.bucket_metadata_heap = bucket_metadata_after;
  sample.run_metadata_io_allocation_bytes =
      run_metadata_io_allocation_bytes;
  sample.bytes_with_fences = bytes_with_fences;
  sample.entries = mb.entries;
  sample.duplicate_entries = mb.duplicate_entries;
  sample.staging_entries = mb.staging_entries;
  sample.retiring_entries = mb.retiring_entries;
  sample.buffer_used_bytes = mb.buffer_used_bytes;
  sample.buffer_cap_bytes = mb.buffer_cap_bytes;
  sample.staging_buffer_cap_bytes = mb.staging_buffer_cap_bytes;
  sample.table_bytes = mb.table_bytes;
  sample.main_table_bytes = mb.main_table_bytes;
  sample.staging_table_bytes = mb.staging_table_bytes;
  sample.empty_table_bytes = mb.empty_table_bytes;
  sample.seg_slack_bytes = mb.seg_slack_bytes;
  sample.lock_bytes = mb.lock_bytes;
  sample.attached_segs = mb.attached_segs;
  sample.useful_segs = mb.useful_segs;
  sample.seg_bytes = mb.seg_bytes;
  sample.seg_allocs = mb.seg_allocs;
  sample.seg_frees = mb.seg_frees;
  sample.layout_rebuilds = mb.layout_rebuilds;
  sample.release_calls = mb.release_calls;
  sample.release_skipped = mb.release_skipped;
  sample.lazy_widen_drain_limit_bytes =
      mb.lazy_widen_drain_limit_bytes;
  sample.lazy_widen_drain_peak_bytes =
      mb.lazy_widen_drain_peak_bytes;
  sample.lazy_widen_drain_max_parent_bytes =
      mb.lazy_widen_drain_max_parent_bytes;
  sample.lazy_widen_drain_deferrals =
      mb.lazy_widen_drain_deferrals;
  sample.logical_capacity_bits_per_route =
      logical_capacity_bits_per_route;
  sample.fence_bits_per_route = fence_bits_per_route;
  sample.logical_fence_bits_per_route = logical_fence_bits_per_route;
  sample.logical_capacity_with_fences_bits_per_route =
      logical_capacity_with_fences_bits_per_route;
  sample.bpe = bpe;
  sample.bpe_with_fences = bpe_with_fences;
  sample.physical_accounting_valid =
      physical_accounting_valid && allin_sum_valid;
  sample.migrating = mb.migrating;
  const auto now_steady = std::chrono::steady_clock::now();
  const auto now_system = std::chrono::system_clock::now();
  RoutingSample record{
      routing_samples.size(),
      static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
          now_system.time_since_epoch()).count()),
      static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
          now_steady - routing_sampler_started).count()),
      mb.mig_flips_walk,
      fence_accounting_stable,
      bucket_metadata_accounting_stable,
      run_metadata_io_accounting_stable,
      route_memory_accounting_stable,
      route_memory_after.sequence,
      sample};
  routing_samples.push_back(record);
  if (routing_samples_out) {
    routing_samples_out << RoutingSampleRow(record) << '\n';
    // This is intentionally a userspace flush, not an fsync. It makes the
    // latest paired snapshot inspectable while a long benchmark is running
    // without adding durable-I/O pressure to the database device.
    routing_samples_out.flush();
  }
  // A walk that races chunk flips can double-count some chunks. Preserve the
  // sample, explicitly marked as an upper bound, so a plot has no silent time
  // hole. Never promote it to an extrema claim.
  if (mb.mig_flips_walk != 0 || !fence_accounting_stable ||
      !bucket_metadata_accounting_stable ||
      !run_metadata_io_accounting_stable ||
      !route_memory_accounting_stable ||
      !process_memory.valid || accounting_entries == 0) {
    return process_memory;
  }
  // Byte peak has no denominator problem. Track it for the complete load;
  // the old 95%-of-recordcount gate silently discarded the large middle-of-
  // load folds where route coexistence and geometry changes actually peak.
  if (bytes > routing_byte_peak.bytes) {
    routing_byte_peak = sample;
    PrintRoutingPeak("[axiom-routing-segpeak-live]", routing_byte_peak);
  }
  if (bytes_with_fences > routing_allin_byte_peak.bytes_with_fences) {
    routing_allin_byte_peak = sample;
    PrintRoutingPeak("[axiom-routing-segpeak-allin-live]",
                     routing_allin_byte_peak);
  }
  // BPE has a tiny-denominator problem during seed geometry. Ignore the first
  // 10% of the requested load; the numerator here is the physical Rinne RSS
  // plus allocator-charged topology and live non-Rinne route scratch. The
  // paired all-in extrema additionally include exact BucketMetadata glibc
  // chunks, including rounding/header cost and transient snapshots. The
  // complete sparse prefix remains
  // available in routing-samples.tsv.
  if (accounting_entries >= routing_sample_entry_floor &&
      bpe > routing_bpe_worst.bpe) {
    routing_bpe_worst = sample;
    PrintRoutingPeak("[axiom-routing-segworst-live]", routing_bpe_worst);
  }
  if (accounting_entries >= routing_sample_entry_floor &&
      bpe_with_fences > routing_allin_bpe_worst.bpe_with_fences) {
    routing_allin_bpe_worst = sample;
    PrintRoutingPeak("[axiom-routing-segworst-allin-live]",
                     routing_allin_bpe_worst);
  }
  return process_memory;
}

void StartRoutingSampler(axiom::Database* db, uint64_t record_count,
                         uint64_t sample_ms) {
  routing_byte_peak = {};
  routing_bpe_worst = {};
  routing_allin_byte_peak = {};
  routing_allin_bpe_worst = {};
  routing_samples.clear();
  if (routing_samples_out.is_open()) routing_samples_out.close();
  routing_samples_out.clear();
  if (!routing_samples_path.empty()) {
    routing_samples_out.open(routing_samples_path,
                             std::ios::out | std::ios::trunc);
    if (routing_samples_out) {
      routing_samples_out << kRoutingSamplesHeader << '\n';
      routing_samples_out.flush();
    } else {
      std::cerr << "[axiom-routing-sampler] warning=cannot-open-live-output"
                << " path=" << routing_samples_path << '\n';
    }
  }
  routing_sampler_started = std::chrono::steady_clock::now();
  memory_peak = {};
  // One percent is still seed geometry at billion-record scale. Ten percent
  // excludes that expected sparse overhead while retaining the large
  // middle-of-load folds that the historical 95-percent gate hid.
  routing_sample_entry_floor = std::max<uint64_t>(1, record_count / 10);
  std::cerr << "[axiom-routing-sampler] interval_ms=" << sample_ms
            << " byte_peak_floor_entries=1"
            << " bpe_worst_floor_entries="
            << routing_sample_entry_floor
            << " memory_source=" << (resident_memory_sampling ? "pagemap-scan" : "smaps")
            << " bpe_numerator=rinne-resident-rss+topology-physical-footprint+route-scratch-reserved"
            << " allin_bpe_numerator=route-numerator+bucket-metadata-malloc-chunk-footprint+run-metadata-io-malloc-chunk-footprint"
            << " map_reservations=diagnostic-already-in-rinne-rss"
            << " fences_included=paired-with-and-without\n";
  routing_sampler_stop.store(false, std::memory_order_release);
  routing_sampler = std::thread([db, sample_ms] {
    NameCurrentThreadStack();
    // Reuse the existing sampler, not the scan hot path. Cumulative counters
    // plus absolute timestamps support exact per-window deltas across folds.
    std::ofstream scans;
    const char* scan_progress = std::getenv("AXIOM_SCAN_PROGRESS");
    if ((axiom::PhaseTrace::Enabled() ||
         (scan_progress && scan_progress[0] == '1')) && !routing_samples_path.empty()) {
      scans.open(routing_samples_path + ".scans.tsv");
      scans << "unix_us\tmono_us\tscans\titems\truns\tpages\tdecoded\twaves"
               "\tmem_cursors\ttail_records\terrors\tscan_io_ops\tscan_io_ns"
               "\tscan_io_bytes\tcmp_read_ops\tcmp_read_ns\tcmp_read_bytes"
               "\tcmp_write_ops\tcmp_write_ns\tcmp_write_bytes\tbg_limit"
               "\tbg_inflight\tscan_grants\tscan_queue_ns\tfg_lat_us\tfg_base_us"
               "\tthrottles\ttiers\tdeferred_runs\tresumed_runs"
               "\tadmission_rate\tadmission_requests\tadmission_wait_ns"
               "\tadmission_up\tadmission_down\n";
    }
    while (!routing_sampler_stop.load(std::memory_order_acquire)) {
      const auto process_memory = CaptureRoutingMemory(db);
      CaptureMemoryPeak(db);
      memory_ledger.MaybeCapture(db, &process_memory);
      if (scans) {
        const auto s = db->GetScanStats();
        const auto io = axiom::IoAccount::Instance().Snapshot();
        const auto sched = axiom::IoScheduler::Instance().GetStats();
        const auto utc = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        scans << utc << '\t' << io.wall_ns / 1000 << '\t' << s.scans
              << '\t' << s.items << '\t' << s.runs_consulted
              << '\t' << s.pages_read << '\t' << s.pages_decoded << '\t' << s.waves
              << '\t' << s.memtable_cursors << '\t' << s.memtable_tail_records
              << '\t' << s.errors;
        for (auto c : {axiom::IoAccount::kScanRead, axiom::IoAccount::kCompactRead,
                       axiom::IoAccount::kCompactWrite})
          scans << '\t' << io.ops[c] << '\t' << io.busy_ns[c] << '\t' << io.bytes[c];
        scans << '\t' << sched.bg_limit_units << '\t' << sched.bg_inflight_units
              << '\t' << sched.classes[axiom::IoAccount::kScanRead].grants
              << '\t' << sched.classes[axiom::IoAccount::kScanRead].queue_ns
              << '\t' << sched.fg_lat_us << '\t' << sched.fg_base_us
              << '\t' << sched.throttles << '\t';
        const auto tiers = db->RunsPerTier();
        for (size_t i = 0; i < tiers.size(); ++i) scans << (i ? "," : "") << tiers[i];
        scans << '\t' << s.runs_deferred << '\t' << s.runs_resumed
              << '\t' << s.admission_rate << '\t' << s.admission_requests
              << '\t' << s.admission_wait_ns << '\t' << s.admission_up
              << '\t' << s.admission_down << '\n';
        scans.flush();
      }
      const uint64_t slices = std::max<uint64_t>(1, sample_ms / 10);
      for (uint64_t i = 0; i < slices; ++i) {
        if (routing_sampler_stop.load(std::memory_order_acquire)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    }
  });
}

void PrintRoutingSamples() {
  const bool streamed_live = routing_samples_out.is_open();
  if (streamed_live) {
    routing_samples_out.flush();
    routing_samples_out.close();
  }
  std::ofstream out;
  if (!streamed_live && !routing_samples_path.empty()) {
    out.open(routing_samples_path, std::ios::out | std::ios::trunc);
    if (out) out << kRoutingSamplesHeader << '\n';
  }
  for (const RoutingSample& record : routing_samples) {
    const std::string row = RoutingSampleRow(record);
    if (out) out << row << '\n';
    std::cerr << "[axiom-routing-sample] " << row << '\n';
  }
  if (out) out.close();
  std::cerr << "[axiom-routing-samples] count=" << routing_samples.size()
            << " interval_data=full"
            << " path=" << (routing_samples_path.empty()
                                ? std::string("log-only")
                                : routing_samples_path)
            << " format=tsv-v7-physical-residency-source"
            << " write_mode=" << (streamed_live ? "live-flush" : "cleanup")
            << '\n';
}

void StopRoutingSampler(axiom::Database* db) {
  routing_sampler_stop.store(true, std::memory_order_release);
  if (routing_sampler.joinable()) routing_sampler.join();
  const auto process_memory = CaptureRoutingMemory(db);
  CaptureMemoryPeak(db);
  memory_ledger.Capture(db, "foreground-end", &process_memory);
  PrintMemoryPeak();
}

void PrintRoutingPeak(const char* label, const RoutingPeak& peak) {
  const uint64_t accounting_entries = peak.entries > peak.duplicate_entries
      ? peak.entries - peak.duplicate_entries : peak.entries;
  std::cerr << label
            << " bytes=" << peak.bytes
            << " bytes_without_fences=" << peak.bytes
            << " MB=" << peak.bytes / 1000000.0
            << " physical_accounting_valid="
            << (peak.physical_accounting_valid ? 1 : 0)
            << " memory_source=" << axiom::ProcessMemorySourceName(peak.memory_source)
            << " numerator=rinne-resident-rss+topology-physical-footprint+route-scratch-reserved"
            << " allin_numerator=route-numerator+bucket-metadata-malloc-chunk-footprint+run-metadata-io-malloc-chunk-footprint"
            << " rinne_rss_bytes=" << peak.rinne_rss_bytes
            << " topology_allocation_bytes="
            << peak.topology_allocation_bytes
            << " topology_malloc_allocation_bytes="
            << peak.topology_malloc_allocation_bytes
            << " route_scratch_reserved_bytes="
            << peak.route_scratch_reserved_bytes
            << " route_scratch_reserved_peak_bytes="
            << peak.route_scratch_reserved_peak_bytes
            << " route_map_debt_reserved_bytes="
            << peak.route_map_debt_reserved_bytes
            << " route_map_debt_reserved_peak_bytes="
            << peak.route_map_debt_reserved_peak_bytes
            << " route_map_transient_reserved_bytes="
            << peak.route_map_transient_reserved_bytes
            << " route_map_transient_reserved_peak_bytes="
            << peak.route_map_transient_reserved_peak_bytes
            << " route_gate_reserved_bytes="
            << peak.route_gate_reserved_bytes
            << " route_gate_reserved_peak_bytes="
            << peak.route_gate_reserved_peak_bytes
            << " map_reservations_in_numerator=0"
            << " chunk_segment_requested_bytes="
            << peak.chunk_segment_requested_bytes
            << " chunk_segment_allocation_bytes="
            << peak.chunk_segment_allocation_bytes
            << " chunk_segment_allocator_overhead_bytes="
            << peak.chunk_segment_allocator_overhead_bytes
            << " chunk_directory_requested_bytes="
            << peak.chunk_directory_requested_bytes
            << " chunk_directory_allocation_bytes="
            << peak.chunk_directory_allocation_bytes
            << " chunk_directory_allocator_overhead_bytes="
            << peak.chunk_directory_allocator_overhead_bytes
            << " lock_requested_bytes=" << peak.lock_requested_bytes
            << " lock_allocation_bytes=" << peak.lock_allocation_bytes
            << " lock_allocator_overhead_bytes="
            << peak.lock_allocator_overhead_bytes
            << " migration_authority_requested_bytes="
            << peak.migration_authority_requested_bytes
            << " migration_authority_allocation_bytes="
            << peak.migration_authority_allocation_bytes
            << " migration_authority_allocator_overhead_bytes="
            << peak.migration_authority_allocator_overhead_bytes
            << " migration_retirement_requested_bytes="
            << peak.migration_retirement_requested_bytes
            << " migration_retirement_allocation_bytes="
            << peak.migration_retirement_allocation_bytes
            << " migration_retirement_allocator_overhead_bytes="
            << peak.migration_retirement_allocator_overhead_bytes
            << " migration_old_segments_detached="
            << peak.migration_old_segments_detached
            << " migration_old_segment_bytes_detached="
            << peak.migration_old_segment_bytes_detached
            << " logical_capacity_bytes=" << peak.logical_capacity_bytes
            << " logical_fence_bytes=" << peak.fences.total
            << " fence_encoded_bytes="
            << peak.fences.compressed_chunk_seps
            << " fence_overhead_bytes="
            << (peak.fences.total >= peak.fences.compressed_chunk_seps
                    ? peak.fences.total - peak.fences.compressed_chunk_seps : 0)
            << " fence_inter_chunk_bytes=" << peak.fences.inter_chunk_seps
            << " fence_pointer_bytes=" << peak.fences.fence_pointers_raw
            << " fence_bitmap_bytes=" << peak.fences.valid_bitmaps
            << " fence_sstable_id_bytes=" << peak.fences.sstable_ids
            << " fence_chunk_struct_bytes=" << peak.fences.chunk_structs
            << " fence_chunks="
            << peak.fences.restart_chunks + peak.fences.legacy_chunks
            << " fence_buckets=" << peak.fences.buckets
            << " bucket_metadata_requested_bytes="
            << peak.bucket_metadata_heap.current_requested_bytes
            << " bucket_metadata_usable_bytes="
            << peak.bucket_metadata_heap.current_usable_bytes
            << " bucket_metadata_allocation_bytes="
            << peak.bucket_metadata_heap.current_chunk_bytes
            << " bucket_metadata_allocations="
            << peak.bucket_metadata_heap.current_allocations
            << " bucket_metadata_fence_image_requested_bytes="
            << peak.bucket_metadata_heap.current_fence_image_requested_bytes
            << " bucket_metadata_fence_image_usable_bytes="
            << peak.bucket_metadata_heap.current_fence_image_usable_bytes
            << " bucket_metadata_fence_image_allocation_bytes="
            << peak.bucket_metadata_heap.current_fence_image_chunk_bytes
            << " bucket_metadata_unique_fence_images="
            << peak.bucket_metadata_heap.current_fence_images
            << " run_metadata_io_allocation_bytes="
            << peak.run_metadata_io_allocation_bytes
            << " bytes_with_fences=" << peak.bytes_with_fences
            << " entries=" << peak.entries
            << " accounting_entries=" << accounting_entries
            << " duplicate_entries=" << peak.duplicate_entries
            << " staging_entries=" << peak.staging_entries
            << " retiring_entries=" << peak.retiring_entries
            << " buffer_used_bytes=" << peak.buffer_used_bytes
            << " buffer_cap_bytes=" << peak.buffer_cap_bytes
            << " staging_buffer_cap_bytes=" << peak.staging_buffer_cap_bytes
            << " table_bytes=" << peak.table_bytes
            << " main_table_bytes=" << peak.main_table_bytes
            << " staging_table_bytes=" << peak.staging_table_bytes
            << " empty_table_bytes=" << peak.empty_table_bytes
            << " segment_slack_bytes=" << peak.seg_slack_bytes
            << " lock_bytes=" << peak.lock_bytes
            << " attached_segs=" << peak.attached_segs
            << " useful_segs=" << peak.useful_segs
            << " seg_bytes=" << peak.seg_bytes
            << " seg_allocs=" << peak.seg_allocs
            << " seg_frees=" << peak.seg_frees
            << " layout_rebuilds=" << peak.layout_rebuilds
            << " release_calls=" << peak.release_calls
            << " release_skipped=" << peak.release_skipped
            << " lazy_widen_drain_limit_bytes="
            << peak.lazy_widen_drain_limit_bytes
            << " lazy_widen_drain_peak_bytes="
            << peak.lazy_widen_drain_peak_bytes
            << " lazy_widen_drain_max_parent_bytes="
            << peak.lazy_widen_drain_max_parent_bytes
            << " lazy_widen_drain_deferrals="
            << peak.lazy_widen_drain_deferrals
            << " bpe=" << peak.bpe
            << " bpe_without_fences=" << peak.bpe
            << " fence_bpe_physical=" << peak.fence_bits_per_route
            << " bpe_with_fences=" << peak.bpe_with_fences
            << " logical_capacity_bits_per_route="
            << peak.logical_capacity_bits_per_route
            << " logical_fence_bits_per_route="
            << peak.logical_fence_bits_per_route
            << " logical_capacity_with_fences_bits_per_route="
            << peak.logical_capacity_with_fences_bits_per_route
            << " migrating=" << (peak.migrating ? 1 : 0)
            << " fences_included=0 paired_fence_accounting=1"
            << " fence_numerator=bucket-metadata-malloc-chunk-footprint+run-metadata-io-malloc-chunk-footprint\n";
}

uint64_t U64(const Props& p, const char* name, uint64_t fallback) {
  const std::string s = p.GetProperty(name, std::to_string(fallback));
  uint64_t out = 0;
  const auto parsed = std::from_chars(s.data(), s.data() + s.size(), out);
  if (parsed.ec != std::errc{} || parsed.ptr != s.data() + s.size())
    throw std::runtime_error(std::string("invalid integer property ") + name + "=" + s);
  return out;
}

bool Bool(const Props& p, const char* name, bool fallback) {
  const std::string s = p.GetProperty(name, fallback ? "true" : "false");
  if (s == "true" || s == "1") return true;
  if (s == "false" || s == "0") return false;
  throw std::runtime_error(std::string("invalid boolean property ") + name + "=" + s);
}

double Double(const Props& p, const char* name, double fallback) {
  const std::string s = p.GetProperty(name, std::to_string(fallback));
  size_t parsed = 0;
  const double out = std::stod(s, &parsed);
  if (parsed != s.size())
    throw std::runtime_error(std::string("invalid floating-point property ") + name + "=" + s);
  return out;
}

std::string Encode(const std::vector<ycsbc::DB::Field>& fields) {
  std::string out;
  for (const auto& f : fields) {
    const uint32_t nl = f.name.size(), vl = f.value.size();
    out.append(reinterpret_cast<const char*>(&nl), sizeof(nl));
    out.append(f.name);
    out.append(reinterpret_cast<const char*>(&vl), sizeof(vl));
    out.append(f.value);
  }
  return out;
}

bool Decode(const std::vector<uint8_t>& in, std::vector<ycsbc::DB::Field>& fields) {
  size_t pos = 0;
  while (pos < in.size()) {
    uint32_t nl, vl;
    if (in.size() - pos < sizeof(nl)) return false;
    memcpy(&nl, in.data() + pos, sizeof(nl)); pos += sizeof(nl);
    if (in.size() - pos < nl + sizeof(vl)) return false;
    std::string name(reinterpret_cast<const char*>(in.data() + pos), nl); pos += nl;
    memcpy(&vl, in.data() + pos, sizeof(vl)); pos += sizeof(vl);
    if (in.size() - pos < vl) return false;
    fields.push_back({std::move(name), std::string(reinterpret_cast<const char*>(in.data() + pos), vl)});
    pos += vl;
  }
  return true;
}

void PrintIoSchedulerStats(const char* phase) {
  const auto stats = axiom::IoScheduler::Instance().GetStats();
  std::cerr << "[axiom-io-scheduler] phase=" << phase
            << " mode=" << axiom::IoScheduler::ModeName(stats.mode)
            << " slots=" << stats.slots
            << " inflight=" << stats.inflight
            << " adaptive=" << (stats.adaptive ? 1 : 0)
            << " productive_depth=" << stats.productive_depth
            << " exploration_depth=" << stats.exploration_depth
            << " depth_explorations=" << stats.depth_explorations
            << " tier_pressure=" << stats.tier_pressure
            << " flush_pressure=" << stats.flush_pressure;
  if (stats.mode == axiom::IoScheduler::Mode::kLatency) {
    std::cerr << " bg_limit_units=" << stats.bg_limit_units
              << " bg_inflight_units=" << stats.bg_inflight_units
              << " bg_floor=" << stats.bg_floor_units
              << " bg_cap=" << stats.bg_cap_units
              << " fg_lat_us=" << stats.fg_lat_us
              << " fg_base_us=" << stats.fg_base_us
              << " target_us=" << stats.target_us
              << " ticks=" << stats.ticks
              << " throttles=" << stats.throttles
              << " releases=" << stats.releases
              << " idle_opens=" << stats.idle_opens
              << " bg_waits=" << stats.bg_waits
              << " bg_wait_ms=" << stats.bg_wait_ns / 1000000;
  }
  for (int i = 0; i < axiom::IoAccount::kNumClasses; ++i) {
    const auto c = static_cast<axiom::IoAccount::Class>(i);
    const auto& s = stats.classes[static_cast<size_t>(i)];
    std::cerr << ' ' << axiom::IoAccount::Name(c)
              << "={q:" << s.queued
              << ",qu:" << s.queued_units
              << ",in:" << s.inflight
              << ",inu:" << s.inflight_units
              << ",shared_cap:" << s.productive_depth
              << ",grants:" << s.grants
              << ",wait_ns:" << s.queue_ns
              << ",service_ns:" << s.service_ns << '}';
  }
  std::cerr << '\n';
}

void PrintFlushProfile(const char* phase) {
  const auto p = axiom::GetFlushProfileStats();
  std::cerr << "[axiom-flush-profile] phase=" << phase
            << " flushes=" << p.flushes
            << " successful=" << p.successful_flushes
            << " records_snapshotted=" << p.records_snapshotted
            << " records_emitted=" << p.records_emitted
            << " sstables=" << p.sstables_emitted
            << " chunks=" << p.chunks_emitted
            << " total_ns=" << p.total_ns
            << " snapshot_sort_ns=" << p.snapshot_sort_ns
            << " page_acquire_ns=" << p.page_acquire_ns
            << " page_drain_ns=" << p.page_drain_ns
            << " route_batch_ns=" << p.route_batch_ns
            << " route_witness_ns=" << p.route_witness_ns
            << " fence_encode_ns=" << p.fence_encode_ns
            << " sstable_fsync_ns=" << p.sstable_fsync_ns
            << " metadata_fsync_ns=" << p.metadata_fsync_ns
            << " trl_segment_ns=" << p.trl_segment_ns << '\n';
}

void PrintL0Debt(axiom::Database* db, const char* phase) {
  const auto s = db->GetL0GenerationStats();
  const uint64_t runs_per_generation =
      std::max<uint32_t>(1, s.runs_per_generation);
  const uint64_t capacity =
      static_cast<uint64_t>(s.configured_generations) * runs_per_generation;
  const auto generations_for = [runs_per_generation](size_t runs) {
    return (static_cast<uint64_t>(runs) + runs_per_generation - 1) /
           runs_per_generation;
  };
  std::cerr << "[axiom-l0-debt] phase=" << phase
            << " configured_generations=" << s.configured_generations
            << " full_speed_generations=" << s.full_speed_generations
            << " runs_per_generation=" << s.runs_per_generation
            << " capacity_runs=" << capacity
            << " current_runs=" << s.current_logical_runs
            << " current_generations=" << generations_for(s.current_logical_runs)
            << " current_admission_divisor_milli="
            << s.current_admission_divisor_milli
            << " peak_runs=" << s.peak_logical_runs
            << " peak_generations=" << generations_for(s.peak_logical_runs)
            << " peak_admission_divisor_milli="
            << s.peak_admission_divisor_milli
            << '\n';
}
}

namespace ycsbc {
std::mutex AxiomDB::mu_;
std::unique_ptr<axiom::storage::Mount> AxiomDB::pool_mount_;
std::unique_ptr<axiom::Database> AxiomDB::db_;
unsigned AxiomDB::refs_ = 0;
bool AxiomDB::debug_misses_ = false;
std::mutex AxiomDB::debug_log_mu_;
std::atomic<uint32_t> AxiomDB::debug_miss_count_{0};
std::atomic<uint64_t> AxiomDB::read_not_found_count_{0};
std::atomic<uint64_t> AxiomDB::read_get_error_count_{0};
std::atomic<uint64_t> AxiomDB::read_decode_error_count_{0};
std::atomic<uint64_t> AxiomDB::scan_count_{0};
std::atomic<uint64_t> AxiomDB::scan_items_{0};
std::atomic<uint64_t> AxiomDB::scan_error_count_{0};
std::atomic<uint64_t> AxiomDB::scan_decode_error_count_{0};

namespace {
void PrintScanStats(const axiom::Database* db, const char* phase,
                    uint64_t adapter_scans, uint64_t adapter_items,
                    uint64_t scan_errors, uint64_t decode_errors) {
  const auto s = db->GetScanStats();
  const double per = s.scans ? 1.0 / static_cast<double>(s.scans) : 0.0;
  std::cerr << "[axiom-scan] phase=" << phase
            << " scans=" << s.scans
            << " items=" << s.items
            << " adapter_scans=" << adapter_scans
            << " adapter_items=" << adapter_items
            << " items_per_scan=" << static_cast<double>(s.items) * per
            << " pages_per_scan=" << static_cast<double>(s.pages_read) * per
            << " pages_decoded_per_scan=" << static_cast<double>(s.pages_decoded) * per
            << " waves_per_scan=" << static_cast<double>(s.waves) * per
            << " bytes_per_scan=" << static_cast<double>(s.page_bytes) * per
            << " runs_per_scan=" << static_cast<double>(s.runs_consulted) * per
            << " deferred_runs=" << s.runs_deferred
            << " resumed_runs=" << s.runs_resumed
            << " memtable_items_per_scan="
            << static_cast<double>(s.memtable_items) * per
            << " disk_items_per_scan=" << static_cast<double>(s.disk_items) * per
            << " memtable_cursors_per_scan="
            << static_cast<double>(s.memtable_cursors) * per
            << " tail_records_per_scan="
            << static_cast<double>(s.memtable_tail_records) * per
            << " index_builds=" << s.memtable_index_builds
            << " scan_errors=" << scan_errors
            << " db_errors=" << s.errors
            << " decode_errors=" << decode_errors
            << " admission_rate=" << s.admission_rate
            << " admission_requests=" << s.admission_requests
            << " admission_wait_ns=" << s.admission_wait_ns
            << " admission_up=" << s.admission_up
            << " admission_down=" << s.admission_down
            << " cache_pages_per_scan=" << static_cast<double>(s.cache_pages) * per << '\n';
  {
    const auto tiers = db->RunsPerTier();
    std::cerr << "[axiom-tiers] phase=" << phase << " runs_per_tier=";
    size_t total = 0;
    for (size_t i = 0; i < tiers.size(); ++i) { std::cerr << (i ? "," : "") << tiers[i]; total += tiers[i]; }
    std::cerr << " total=" << total << " idle_folds=" << db->IdleFolds() << " idle_l0_closes=" << db->IdleL0Closes() << '\n';
  }
  const auto pc = db->GetPageCacheStats();
  const uint64_t lookups = pc.hits + pc.misses;
  std::cerr << "[axiom-cache] phase=" << phase
            << " budget_mb=" << (pc.budget_bytes >> 20)
            << " floor_bytes=" << pc.floor_bytes
            << " elastic_bytes=" << pc.elastic_bytes
            << " elastic_peak_bytes=" << pc.elastic_peak_bytes
            << " elastic_control_bytes=" << pc.elastic_control_bytes
            << " elastic_grows=" << pc.elastic_grows
            << " elastic_shrinks=" << pc.elastic_shrinks
            << " target_bytes=" << pc.target_bytes
            << " write_headroom_bytes=" << pc.write_headroom_bytes
            << " fill_bps=" << pc.fill_bytes_per_sec
            << " drain_bps=" << pc.drain_bytes_per_sec
            << " slots=" << pc.slots
            << " resident=" << pc.resident
            << " hits=" << pc.hits
            << " misses=" << pc.misses
            << " hit_rate=" << (lookups ? static_cast<double>(pc.hits) / static_cast<double>(lookups) : 0.0)
            << " inserts=" << pc.inserts
            << " evictions=" << pc.evictions
            << " drops=" << pc.drops << '\n';
}
}  // namespace

void AxiomDB::Init() {
  std::lock_guard<std::mutex> lock(mu_);
  ++refs_;
  if (db_) return;
  debug_misses_ = Bool(*props_, "axiom.debug_misses", false);
  debug_miss_count_.store(0, std::memory_order_relaxed);
  read_not_found_count_.store(0, std::memory_order_relaxed);
  read_get_error_count_.store(0, std::memory_order_relaxed);
  read_decode_error_count_.store(0, std::memory_order_relaxed);
  scan_count_.store(0, std::memory_order_relaxed);
  scan_items_.store(0, std::memory_order_relaxed);
  scan_error_count_.store(0, std::memory_order_relaxed);
  scan_decode_error_count_.store(0, std::memory_order_relaxed);
  axiom::DatabaseConfig c;
  c.data_directory = props_->GetProperty("axiom.dbpath", "./axiom-ycsb-data");
  const std::string storage_backend = props_->GetProperty("axiom.storage_backend", "directory");
  if (storage_backend == "file") c.storage.backend = axiom::storage::Backend::PrewrittenFile;
  else if (storage_backend == "raw") c.storage.backend = axiom::storage::Backend::RawDevice;
  else if (storage_backend != "directory") throw std::invalid_argument("axiom.storage_backend must be directory, file, or raw");
  c.storage.path = props_->GetProperty("axiom.storage_path", "");
  if (c.storage.backend != axiom::storage::Backend::Directory && c.storage.path.empty())
    throw std::invalid_argument("axiom.storage_path is required for a pool backend");
  c.size_tiered = Bool(*props_, "axiom.size_tiered", true);
  c.rolling_bottom = Bool(*props_, "axiom.rolling_bottom", false);
  c.fused_l0_promotion = Bool(
      *props_, "axiom.fused_l0_promotion", c.fused_l0_promotion);
  c.coalesced_l0_flush = Bool(
      *props_, "axiom.coalesced_l0_flush", c.coalesced_l0_flush);
  c.disable_wal = Bool(*props_, "axiom.disable_wal", false);
  c.align_small_records = Bool(
      *props_, "axiom.align_small_records", c.align_small_records);
  c.page_cache_bytes = U64(*props_, "axiom.page_cache_bytes", c.page_cache_bytes);
  c.page_cache_share_pipeline = Bool(*props_, "axiom.page_cache_share_pipeline", false);
  const std::string idle_tail_policy = props_->GetProperty(
      "axiom.page_cache_idle_tail_policy", "drain");
  if (idle_tail_policy == "retain-bounded")
    c.page_cache_idle_tail_policy = axiom::PipelineCachePolicy::IdleTailPolicy::kRetainBounded;
  else if (idle_tail_policy != "drain")
    throw std::invalid_argument("axiom.page_cache_idle_tail_policy must be drain or retain-bounded");
  c.fold_idle_ms = U64(*props_, "axiom.fold_idle_ms", c.fold_idle_ms);
  c.fold_min_runs = U64(*props_, "axiom.fold_min_runs", c.fold_min_runs);
  c.fold_l0_min_runs = U64(*props_, "axiom.fold_l0_min_runs", c.fold_l0_min_runs);
  c.wal_max_bytes_threshold = U64(
      *props_, "axiom.wal_max_bytes", c.wal_max_bytes_threshold);
  c.wal_max_entries_threshold = U64(
      *props_, "axiom.wal_max_entries", c.wal_max_entries_threshold);
  if (c.wal_max_bytes_threshold == 0 || c.wal_max_entries_threshold == 0) {
    throw std::runtime_error(
        "axiom WAL byte and entry thresholds must both be positive");
  }
  c.num_memtables = U64(*props_, "axiom.memtable_shards", 0);
  c.adaptive_memtable_shards = Bool(
      *props_, "axiom.adaptive_memtable_shards",
      c.adaptive_memtable_shards);
  c.max_memtable_size = U64(*props_, "axiom.memtable_bytes", c.max_memtable_size);
  c.memtable_pipeline_budget_bytes = U64(
      *props_, "axiom.memtable_pipeline_budget_bytes",
      c.memtable_pipeline_budget_bytes);
  c.resident_pipeline_budget_bytes = U64(
      *props_, "axiom.resident_pipeline_budget_bytes",
      c.resident_pipeline_budget_bytes);
  c.memtable_expected_entry_bytes = U64(
      *props_, "axiom.memtable_expected_entry_bytes", c.memtable_expected_entry_bytes);
  c.max_adaptive_memtable_size = U64(*props_, "axiom.adaptive_memtable_bytes", c.max_adaptive_memtable_size);
  c.flush_backlog_slowdown_sets = U64(
      *props_, "axiom.flush_backlog_slowdown_sets", c.flush_backlog_slowdown_sets);
  c.flush_backlog_stop_sets = U64(
      *props_, "axiom.flush_backlog_stop_sets", c.flush_backlog_stop_sets);
  c.delayed_write_bytes_per_sec = U64(
      *props_, "axiom.delayed_write_bytes_per_sec",
      c.delayed_write_bytes_per_sec);
  c.max_immutable_memtable_sets = U64(
      *props_, "axiom.max_immutable_memtable_sets", c.max_immutable_memtable_sets);
  const uint64_t l0_max_generations = U64(
      *props_, "axiom.l0_max_generations", c.l0_max_generations);
  if (l0_max_generations == 0 ||
      l0_max_generations > axiom::kTrlMaxLevels - 3) {
    throw std::runtime_error(
        "axiom.l0_max_generations must be in [1,61]");
  }
  c.l0_max_generations = static_cast<uint32_t>(l0_max_generations);
  const uint64_t l0_full_speed_generations = U64(
      *props_, "axiom.l0_full_speed_generations",
      c.l0_full_speed_generations);
  if (l0_full_speed_generations > axiom::kTrlMaxLevels - 3) {
    throw std::runtime_error(
        "axiom.l0_full_speed_generations must be in [0,61]");
  }
  c.l0_full_speed_generations =
      static_cast<uint32_t>(l0_full_speed_generations);
  c.malloc_trim_interval_ms = U64(
      *props_, "axiom.malloc_trim_interval_ms", c.malloc_trim_interval_ms);
  c.num_flush_threads = U64(*props_, "axiom.flush_threads", 8);
  c.num_flush_sort_threads = U64(
      *props_, "axiom.flush_sort_threads", c.num_flush_sort_threads);
  c.num_compaction_threads = U64(*props_, "axiom.compaction_threads", 4);
  c.merge_partitions = U64(*props_, "axiom.merge_partitions", c.merge_partitions);
  // `axiom.k` is the legacy uniform setting. New callers can widen L0
  // independently: TRLMap makes the extra L0 run-id bit cheap because L0
  // holds a small fraction of the routes, while deeper levels retain the
  // narrower default cap.
  const uint64_t legacy_k = U64(*props_, "axiom.k", c.k_l0);
  c.k_l0 = U64(*props_, "axiom.k_l0", legacy_k);
  c.k_general = U64(
      *props_, "axiom.k_general",
      props_->ContainsKey("axiom.k") ? legacy_k : c.k_general);
  c.trlmap_bit_space_power = U64(*props_, "axiom.trlmap_bsp", c.trlmap_bit_space_power);
  c.trlmap_lookahead_bits = U64(*props_, "axiom.trlmap_lookahead", c.trlmap_lookahead_bits);
  c.trlmap_governor_fill_target = Double(
      *props_, "axiom.trlmap_governor_fill", c.trlmap_governor_fill_target);
  c.trlmap_governor_fpr = Double(
      *props_, "axiom.trlmap_governor_fpr", c.trlmap_governor_fpr);
  c.trlmap_widen_poll_ms = U64(
      *props_, "axiom.trlmap_governor_poll_ms", c.trlmap_widen_poll_ms);
  // Database establishes its logical namespace before opening any files.
  const char* lazy_env = std::getenv("AXIOM_TRLMAP_LAZY_SEGS");
  const bool lazy_segments = lazy_env == nullptr || lazy_env[0] != '0';
  const char* arena_env = std::getenv("MALLOC_ARENA_MAX");
  const uint64_t memory_sample_ms =
      U64(*props_, "axiom.memory_sample_ms", 0);
  const auto memory_sampler = props_->GetProperty("axiom.memory_sampler", "pagemap");
  if (memory_sampler != "pagemap" && memory_sampler != "smaps")
    throw std::invalid_argument("axiom.memory_sampler must be pagemap or smaps");
  resident_memory_sampling = memory_sampler == "pagemap";
  if (resident_memory_sampling &&
      !axiom::ReadProcessMemoryResidentSnapshot().valid)
    throw std::runtime_error(
        "bounded physical-memory sampling unavailable; use a kernel supporting "
        "PAGEMAP_SCAN or explicitly select axiom.memory_sampler=smaps "
        "(intrusive diagnostic mode)");
  // The status thread writes progress concurrently. Build this record first
  // and emit it with one stream insertion so progress cannot splice digits
  // into a value and make the load gate reject a healthy run.
  std::ostringstream config_line;
  config_line << "AXIOM_CONFIG wal="
            << (c.disable_wal ? "disabled" : "enabled")
            << " storage_backend=" << storage_backend
            << " storage_path=" << (c.storage.path.empty() ? "none" : c.storage.path)
            << " align_small_records=" << (c.align_small_records ? 1 : 0)
            << " wal_max_bytes=" << c.wal_max_bytes_threshold
            << " wal_max_entries=" << c.wal_max_entries_threshold
            << " memtable_shards=" << c.num_memtables
            << " adaptive_memtable_shards="
            << (c.adaptive_memtable_shards ? 1 : 0)
            << " memtable_bytes_per_shard=" << c.max_memtable_size
            << " memtable_pipeline_budget_bytes="
            << c.memtable_pipeline_budget_bytes
            << " resident_pipeline_budget_bytes="
            << c.resident_pipeline_budget_bytes
            << " expected_entry_bytes=" << c.memtable_expected_entry_bytes
            << " adaptive_memtable_bytes=" << c.max_adaptive_memtable_size
            << " max_immutable_sets=" << c.max_immutable_memtable_sets
            << " l0_max_generations=" << c.l0_max_generations
            << " l0_full_speed_generations="
            << c.l0_full_speed_generations
            << " delayed_write_bps=" << c.delayed_write_bytes_per_sec
            << " flush_slowdown_sets=" << c.flush_backlog_slowdown_sets
            << " flush_stop_sets=" << c.flush_backlog_stop_sets
            << " flush_threads=" << c.num_flush_threads
            << " flush_sort_threads="
            << (c.num_flush_sort_threads == 0
                    ? std::string("auto")
                    : std::to_string(c.num_flush_sort_threads))
            << " compaction_threads=" << c.num_compaction_threads
            << " merge_partitions=" << c.merge_partitions
            << " lsm_k=" << c.k_l0
            << " lsm_k_l0=" << c.k_l0
            << " lsm_k_general=" << c.k_general
            << " rolling_bottom=" << (c.rolling_bottom ? 1 : 0)
            << " fused_l0_promotion=" << (c.fused_l0_promotion ? 1 : 0)
            << " coalesced_l0_flush=" << (c.coalesced_l0_flush ? 1 : 0)
            << " trl_initial_bsp=" << c.trlmap_bit_space_power
            << " trl_initial_lookahead=" << c.trlmap_lookahead_bits
            << " trl_governor_fill=" << c.trlmap_governor_fill_target
            << " trl_governor_fpr=" << c.trlmap_governor_fpr
            << " trl_governor_poll_ms=" << c.trlmap_widen_poll_ms
            << " malloc_arena_max=" << (arena_env ? arena_env : "unset")
            << " lazy_segments=" << (lazy_segments ? 1 : 0)
            << " memory_sample_ms=" << memory_sample_ms
            << " memory_sampler=" << memory_sampler << '\n';
  std::cerr << config_line.str();
  const std::string storage_namespace = props_->GetProperty("axiom.storage_namespace", "");
  if (!storage_namespace.empty()) {
    // Reuse the pool's existing mount/child-directory mechanism. This changes
    // only the logical filename prefix; it preserves the device and resources.
    if (c.storage.backend == axiom::storage::Backend::Directory ||
        storage_namespace == "." || storage_namespace == ".." ||
        storage_namespace.find('/') != std::string::npos ||
        storage_namespace.find('\0') != std::string::npos)
      throw std::invalid_argument("axiom.storage_namespace requires a pool and one child name");
    pool_mount_ = std::make_unique<axiom::storage::Mount>(c.data_directory, c.storage);
    c.data_directory += "/" + storage_namespace;
    // Resolve all file operations through the enclosing pool mount.
    c.storage = {};
    std::cerr << "[axiom-storage-namespace] name=" << storage_namespace << '\n';
  }
  try {
    db_ = std::make_unique<axiom::Database>(c);
  } catch (...) {
    pool_mount_.reset();
    throw;
  }
  routing_samples_path = props_->GetProperty(
      "axiom.routing_samples_path", "");
  memory_ledger.Start(
      props_->GetProperty("axiom.memory_samples_path", ""),
      memory_sample_ms, U64(*props_, "recordcount", 0), resident_memory_sampling);
  StartRoutingSampler(db_.get(), U64(*props_, "recordcount", 0),
                      U64(*props_, "axiom.routing_sample_ms", 1000));
}

void AxiomDB::Cleanup() {
  std::lock_guard<std::mutex> lock(mu_);
  if (refs_ && --refs_ == 0) {
    // All foreground clients have joined. Close optional admission BEFORE
    // telemetry/sampler joins: their delay must not let the final scan sample
    // start new optimization work. This boundary does no I/O; Shutdown below
    // still owns final flushing, admitted-job drain and durability.
    db_->BeginShutdown();
    // Totals still precede Shutdown's final flush/compaction cleanup work.
    const auto stalls = db_->GetStallTotals();
    std::cerr << "[axiom-write-stalls] phase=foreground"
              << " bp_ns=" << stalls.bp_ns << " bp_count=" << stalls.bp_n
              << " set_ns=" << stalls.set_ns << " set_count=" << stalls.set_n
              << " rot_ns=" << stalls.rot_ns << " rot_count=" << stalls.rot_n
              << " walring_ns=" << stalls.wal_ns
              << " walring_count=" << stalls.wal_n
              << " immut_ns=" << stalls.immut_ns
              << " immut_count=" << stalls.immut_n
              << " flushgate_ns=" << stalls.flushgate_ns
              << " flushgate_count=" << stalls.flushgate_n
              << " flushid_ns=" << stalls.flushid_ns
              << " flushid_count=" << stalls.flushid_n
              << " bp_queue_count=" << stalls.bp_queue_n
              << " bp_tier_count=" << stalls.bp_tier_n
              << " rotlock_ns=" << stalls.rot_lock_ns
              << " rotwalpath_ns=" << stalls.rot_walpath_ns
              << " rotqpush_ns=" << stalls.rot_qpush_ns
              << " rotbytes_ns=" << stalls.rot_bytes_ns
              << " rotslab_ns=" << stalls.rot_slab_ns
              << " rotalloc_ns=" << stalls.rot_alloc_ns
              << " rotwalrot_ns=" << stalls.rot_walrot_ns << '\n';
    const auto wal_sync = db_->GetWalSyncTotals();
    std::cerr << "[axiom-wal-sync] requests=" << wal_sync.requests
              << " completions=" << wal_sync.completions
              << " busy_skips=" << wal_sync.busy_skips
              << " errors=" << wal_sync.errors
              << " busy=" << (wal_sync.busy ? 1 : 0) << '\n';
    const auto io = axiom::IoAccount::Instance().Snapshot();
    std::cerr << "[axiom-ycsb-read-failures] not_found="
              << read_not_found_count_.load(std::memory_order_relaxed)
              << " get_error="
              << read_get_error_count_.load(std::memory_order_relaxed)
              << " decode_error="
              << read_decode_error_count_.load(std::memory_order_relaxed)
              << '\n';
    PrintScanStats(db_.get(), "foreground",
                   scan_count_.load(std::memory_order_relaxed),
                   scan_items_.load(std::memory_order_relaxed),
                   scan_error_count_.load(std::memory_order_relaxed),
                   scan_decode_error_count_.load(std::memory_order_relaxed));
    for (int i = 0; i < axiom::IoAccount::kNumClasses; ++i) {
      const auto c = static_cast<axiom::IoAccount::Class>(i);
      std::cerr << "[axiom-io-foreground] class=" << axiom::IoAccount::Name(c)
                << " ops=" << io.ops[i]
                << " bytes=" << io.bytes[i]
                << " busy_ns=" << io.busy_ns[i]
                << " inflight=" << io.inflight[i] << '\n';
    }
    PrintIoSchedulerStats("foreground");
    PrintFlushProfile("foreground");
    PrintL0Debt(db_.get(), "foreground");
    const auto memtable_locks = axiom::Memtable::GetLockStats();
    std::cerr << "[axiom-memtable-locks] phase=foreground"
              << " exclusive_acquires=" << memtable_locks.ex_acq
              << " exclusive_contended=" << memtable_locks.ex_contend
              << " exclusive_wait_ns=" << memtable_locks.ex_wait_ns
              << " read_probes=" << memtable_locks.sh_acq
              << " read_probe_contended=" << memtable_locks.sh_contend
              << '\n';
    uint64_t cpu_before[axiom::CpuAccount::kNumCpuClasses]{};
    uint64_t cpu_wall_before[axiom::CpuAccount::kNumCpuClasses]{};
    uint64_t cpu_spans_before[axiom::CpuAccount::kNumCpuClasses]{};
    for (int i = 0; i < axiom::CpuAccount::kNumCpuClasses; ++i) {
      const auto c = static_cast<axiom::CpuAccount::Class>(i);
      const auto& counters = axiom::CpuAccount::Instance()[c];
      cpu_before[i] = counters.cpu_ns.load(std::memory_order_relaxed);
      cpu_wall_before[i] = counters.wall_ns.load(std::memory_order_relaxed);
      cpu_spans_before[i] = counters.spans.load(std::memory_order_relaxed);
      std::cerr << "[axiom-cpu-foreground] class=" << axiom::CpuAccount::Name(c)
                << " cpu_ns=" << cpu_before[i]
                << " wall_ns=" << cpu_wall_before[i]
                << " spans=" << cpu_spans_before[i] << '\n';
    }
    const auto compaction_fg = db_->GetCompactionConcurrencyStats();
    std::cerr << "[axiom-compaction-concurrency] phase=foreground"
              << " active=" << compaction_fg.active
              << " peak=" << compaction_fg.peak
              << " executor_threads=" << compaction_fg.executor_threads
              << " active_range_workers="
              << compaction_fg.active_range_workers
              << " peak_range_workers=" << compaction_fg.peak_range_workers
              << " range_batches=" << compaction_fg.range_batches
              << " range_tasks=" << compaction_fg.range_tasks
              << " visibility_transitions="
              << compaction_fg.visibility_transitions
              << " visibility_wait_ns=" << compaction_fg.visibility_wait_ns
              << " visibility_hold_ns=" << compaction_fg.visibility_hold_ns
              << " retired_reader_wait_ns="
              << compaction_fg.retired_reader_wait_ns << '\n';
    StopRoutingSampler(db_.get());
    // The foreground routing sampler historically stopped immediately before
    // Shutdown(), which left the final flush/compaction tail -- including the
    // largest route epoch in load-only validation runs -- completely absent
    // from the detailed memory ledger. Keep the foreground boundary exact,
    // then continue the same periodic ledger through cleanup on a dedicated
    // sampler. Only one thread calls AxiomMemoryLedger at a time.
    std::atomic<bool> cleanup_memory_sampler_stop{false};
    std::thread cleanup_memory_sampler;
    if (memory_ledger.enabled()) {
      cleanup_memory_sampler = std::thread([db = db_.get(),
                                            &cleanup_memory_sampler_stop] {
        NameCurrentThreadStack();
        while (!cleanup_memory_sampler_stop.load(std::memory_order_acquire)) {
          memory_ledger.MaybeCapture(db);
          for (unsigned slice = 0; slice < 10; ++slice) {
            if (cleanup_memory_sampler_stop.load(std::memory_order_acquire))
              break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
          }
        }
      });
    }
    // YCSB's throughput interval has already ended. Settle the final partial
    // memtable and terminate background work. An exact route transfer may
    // instead roll its speculative output back to durable sources; that state
    // is valid only after replay, so final in-memory route metrics are
    // deliberately suppressed below rather than mislabeled as durable state.
    db_->Shutdown();
    const auto wal_pipeline = axiom::WAL::GetWritePipelineTotals();
    if (wal_pipeline.submitted_blocks || wal_pipeline.errors) {
      std::cerr << "[axiom-wal-write-pipeline] submitted_blocks=" << wal_pipeline.submitted_blocks
                << " completed_blocks=" << wal_pipeline.completed_blocks
                << " peak_active_writers=" << wal_pipeline.peak_active_writers
                << " live_buffer_bytes=" << wal_pipeline.live_buffer_bytes
                << " peak_buffer_bytes=" << wal_pipeline.peak_buffer_bytes
                << " errors=" << wal_pipeline.errors << '\n';
    }
    const auto storage_stats = pool_mount_ ? pool_mount_->stats() : db_->GetStorageStats();
    if (storage_stats.capacity_bytes) {
      std::cerr << "[axiom-storage] phase=settled capacity_bytes=" << storage_stats.capacity_bytes
                << " usable_bytes=" << storage_stats.usable_bytes
                << " allocated_bytes=" << storage_stats.allocated_bytes
                << " peak_allocated_bytes=" << storage_stats.peak_allocated_bytes
                << " reserved_bytes=" << storage_stats.reserved_bytes
                << " peak_occupied_bytes=" << storage_stats.peak_occupied_bytes
                << " peak_scope=mount_lifetime"
                << " logical_bytes=" << storage_stats.logical_bytes
                << " retired_pinned_bytes=" << storage_stats.retired_pinned_bytes
                << " files=" << storage_stats.files
                << " extent_map_bytes=" << storage_stats.allocator_bytes
                << " write_tail_bytes=" << storage_stats.write_tail_bytes
                << " catalog_commits=" << storage_stats.catalog_commits
                << " catalog_checkpoints=" << storage_stats.catalog_checkpoints << '\n';
    }
    const auto compaction_settled = db_->GetCompactionConcurrencyStats();
    std::cerr << "[axiom-compaction-concurrency] phase=settled"
              << " active=" << compaction_settled.active
              << " peak=" << compaction_settled.peak
              << " executor_threads=" << compaction_settled.executor_threads
              << " active_range_workers="
              << compaction_settled.active_range_workers
              << " peak_range_workers="
              << compaction_settled.peak_range_workers
              << " range_batches=" << compaction_settled.range_batches
              << " range_tasks=" << compaction_settled.range_tasks
              << " visibility_transitions="
              << compaction_settled.visibility_transitions
              << " visibility_wait_ns=" << compaction_settled.visibility_wait_ns
              << " visibility_hold_ns=" << compaction_settled.visibility_hold_ns
              << " retired_reader_wait_ns="
              << compaction_settled.retired_reader_wait_ns << '\n';
    const auto io_after_cleanup = axiom::IoAccount::Instance().Snapshot();
    for (int i = 0; i < axiom::IoAccount::kNumClasses; ++i) {
      const auto c = static_cast<axiom::IoAccount::Class>(i);
      std::cerr << "[axiom-io-cleanup] class=" << axiom::IoAccount::Name(c)
                << " ops=" << (io_after_cleanup.ops[i] - io.ops[i])
                << " bytes=" << (io_after_cleanup.bytes[i] - io.bytes[i])
                << " busy_ns="
                << (io_after_cleanup.busy_ns[i] - io.busy_ns[i])
                << " inflight=" << io_after_cleanup.inflight[i] << '\n';
    }
    PrintIoSchedulerStats("settled");
    PrintFlushProfile("settled");
    PrintL0Debt(db_.get(), "settled");
    for (int i = 0; i < axiom::CpuAccount::kNumCpuClasses; ++i) {
      const auto c = static_cast<axiom::CpuAccount::Class>(i);
      const auto& counters = axiom::CpuAccount::Instance()[c];
      std::cerr << "[axiom-cpu-cleanup] class=" << axiom::CpuAccount::Name(c)
                << " cpu_ns="
                << (counters.cpu_ns.load(std::memory_order_relaxed) -
                    cpu_before[i])
                << " wall_ns="
                << (counters.wall_ns.load(std::memory_order_relaxed) -
                    cpu_wall_before[i])
                << " spans="
                << (counters.spans.load(std::memory_order_relaxed) -
                    cpu_spans_before[i]) << '\n';
    }
    std::cerr << "[axiom-fused-l0] promotions="
              << db_->GetFusedL0PromotionCount() << '\n';
    std::cerr << "[axiom-coalesced-l0] flushes="
              << db_->GetCoalescedL0FlushCount()
              << " input_sets=" << db_->GetCoalescedL0InputSetCount()
              << " max_batch=" << db_->GetCoalescedL0MaxBatch() << '\n';
    const bool routing_requires_reopen = db_->RoutingStateRequiresReopen();
    // Shutdown drains foreground storage work, but the independent routing
    // governor may still be inside its debounce/cooldown window. Capturing its
    // layout immediately stranded a transient field/registry mismatch (for
    // example L4 26/6 with live widths at 5) and made an otherwise durable load
    // fail K_FIELD_DRIFT_LEVELS. Match the standalone benchmark's completion
    // boundary: require five consecutive settled observations, then stop/join
    // the worker so the final metrics cannot race a new governor pass.
    bool governor_settled = false;
    bool governor_timed_out = false;
    uint64_t governor_wait_ms = 0;
    // The wait is BOUNDED. Completed benchmarks used to sit here indefinitely
    // when the governor never reported five consecutive settled polls (three
    // Workload E processes had to be frozen and later stopped by hand on
    // 2026-09-03). Storage work is already drained by Shutdown(); a settle
    // timeout only means the final routing metrics are captured mid-governor
    // and must be read with that caveat, which the state line records.
    const uint64_t governor_settle_timeout_ms =
        U64(*props_, "axiom.governor_settle_timeout_ms", 120000);
    if (auto* trl = db_->GetTRLMap()) {
      if (!routing_requires_reopen) {
        constexpr uint64_t kPollMs = 100;
        constexpr uint64_t kProgressMs = 10000;
        int stable = 0;
        while (stable < 5) {
          stable = trl->GovernorSettled() ? stable + 1 : 0;
          if (stable < 5) {
            if (governor_settle_timeout_ms != 0 &&
                governor_wait_ms >= governor_settle_timeout_ms) {
              governor_timed_out = true;
              break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(kPollMs));
            governor_wait_ms += kPollMs;
            if (governor_wait_ms % kProgressMs == 0) {
              std::cerr << "[axiom-governor-settle] state=waiting"
                        << " waited_ms=" << governor_wait_ms
                        << " timeout_ms=" << governor_settle_timeout_ms
                        << '\n';
            }
          }
        }
        governor_settled = !governor_timed_out;
      }
      trl->StopLevelLoadWorkers();
    }
    cleanup_memory_sampler_stop.store(true, std::memory_order_release);
    if (cleanup_memory_sampler.joinable()) cleanup_memory_sampler.join();
    std::cerr << "[axiom-governor-settle] state="
              << (routing_requires_reopen
                      ? "skipped-reopen"
                      : (governor_settled
                             ? "settled"
                             : (governor_timed_out ? "timeout" : "unavailable")))
              << " waited_ms=" << governor_wait_ms
              << " timeout_ms=" << governor_settle_timeout_ms
              << " routing_requires_reopen=" << (routing_requires_reopen ? 1 : 0)
              << '\n';
    const auto settled_process_memory = !routing_requires_reopen
        ? CaptureRoutingMemory(db_.get(), true)
        : axiom::ReadProcessMemorySnapshot();
    memory_ledger.Capture(db_.get(), "settled", &settled_process_memory);
    PrintRoutingSamples();
    PrintRoutingPeak("[axiom-routing-segpeak]", routing_byte_peak);
    PrintRoutingPeak("[axiom-routing-segpeak-allin]",
                     routing_allin_byte_peak);
    PrintRoutingPeak("[axiom-routing-segworst]", routing_bpe_worst);
    PrintRoutingPeak("[axiom-routing-segworst-allin]",
                     routing_allin_bpe_worst);
    const auto ms = db_->GetMemtablePipelineStats();
    const auto mm = db_->GetMemtableMemoryStats();
    const auto msh = db_->GetMemtableShardStats();
    std::cerr << "[axiom-memory] immutable_sets_peak=" << ms.peak_immutable_sets
              << " immutable_sets_now=" << ms.immutable_sets
              << " queued_sets_now=" << ms.queued_sets
              << " set_capacity_bytes=" << ms.set_capacity_bytes
              << " pipeline_budget_bytes=" << ms.pipeline_budget_bytes
              << " resident_pipeline_budget_bytes="
              << ms.resident_pipeline_budget_bytes
              << " compaction_workspace_budget_bytes="
              << (ms.resident_pipeline_budget_bytes >=
                          ms.pipeline_budget_bytes
                      ? ms.resident_pipeline_budget_bytes -
                            ms.pipeline_budget_bytes
                      : 0)
              << " min_set_reservation_bytes="
              << ms.minimum_set_reservation_bytes
              << " reserved_bytes_now=" << ms.current_reserved_bytes
              << " reserved_bytes_peak=" << ms.peak_reserved_bytes
              << " cache_reserved_bytes=" << ms.cache_reserved_bytes
              << " cache_peak_reserved_bytes=" << ms.cache_peak_reserved_bytes
              << " cache_reclaims=" << ms.cache_reclaims
              << " cache_reclaim_ns=" << ms.cache_reclaim_ns
              << " live_reservations_now=" << ms.live_reservations
              << " live_reservations_peak=" << ms.peak_live_reservations
              << " last_set_reservation_bytes="
              << ms.last_set_reservation_bytes
              << " minimum_grant_bytes=" << ms.minimum_grant_bytes
              << " maximum_grant_bytes=" << ms.maximum_grant_bytes
              << " grant_count=" << ms.grant_count
              << " shrunk_grant_count=" << ms.shrunk_grant_count
              << " reservation_wait_count=" << ms.reservation_wait_count
              << " reservation_wait_ns=" << ms.reservation_wait_ns
              << " compaction_workspace_reserved_bytes="
              << ms.compaction_workspace_reserved_bytes
              << " compaction_workspace_peak_reserved_bytes="
              << ms.compaction_workspace_peak_reserved_bytes
              << " compaction_workspace_live_reservations="
              << ms.compaction_workspace_live_reservations
              << " compaction_workspace_peak_live_reservations="
              << ms.compaction_workspace_peak_live_reservations
              << " compaction_workspace_pending_bytes="
              << ms.compaction_workspace_pending_bytes
              << " compaction_workspace_grant_count="
              << ms.compaction_workspace_grant_count
              << " compaction_workspace_wait_count="
              << ms.compaction_workspace_wait_count
              << " compaction_workspace_wait_ns="
              << ms.compaction_workspace_wait_ns
              << " compaction_workspace_cancel_count="
              << ms.compaction_workspace_cancel_count << '\n';
    std::cerr << "[axiom-memtable-shards] initial=" << msh.initial_shards
              << " maximum=" << msh.maximum_shards
              << " current=" << msh.current_shards
              << " peak=" << msh.peak_shards
              << " generations=" << msh.generations
              << " grows=" << msh.grows
              << " shrinks=" << msh.shrinks << '\n';
    std::cerr << "[axiom-memtable-bytes] active_sets=" << mm.active_sets
              << " active_total=" << mm.active.TotalAllocated()
              << " active_budgeted=" << mm.active.BudgetedBytes()
              << " active_snapshot_reserve="
              << mm.active.flush_snapshot_reservation
              << " active_arena=" << mm.active.arena_allocated
              << " active_records=" << mm.active.record_blocks
              << " active_slots=" << mm.active.slot_array
              << " active_record_directory=" << mm.active.record_directory
              << " immutable_sets=" << mm.immutable_sets
              << " immutable_total=" << mm.immutable.TotalAllocated()
              << " immutable_budgeted=" << mm.immutable.BudgetedBytes()
              << " immutable_snapshot_reserve="
              << mm.immutable.flush_snapshot_reservation
              << " immutable_arena=" << mm.immutable.arena_allocated
              << " immutable_records=" << mm.immutable.record_blocks
              << " immutable_slots=" << mm.immutable.slot_array
              << " immutable_record_directory=" << mm.immutable.record_directory
              << " pooled_objects=" << mm.pooled.objects
              << " pooled_total=" << mm.pooled.TotalAllocated()
              << " pooled_arena=" << mm.pooled.arena_allocated
              << " pooled_records=" << mm.pooled.record_blocks
              << " pooled_slots=" << mm.pooled.slot_array
              << " recycled_slabs=" << mm.recycled_slab_bytes << '\n';
    const auto rs = db_->GetReadStats();
    if (rs.gets != 0) {
      const double g = static_cast<double>(rs.gets);
      std::cerr << "[axiom-read-amp] gets=" << rs.gets
                << " page_reads=" << rs.page_reads
                << " pages_per_get=" << (rs.page_reads / g)
                << " bucket_probes=" << rs.bucket_probes
                << " probes_per_get=" << (rs.bucket_probes / g)
                << " probe_misses=" << rs.probe_misses
                << " misses_per_get=" << (rs.probe_misses / g)
                << " probe_fp=" << rs.probe_fp
                << " probe_stale=" << rs.probe_stale
                << " probe_reprobe=" << rs.probe_reprobe
                << " fallback_passes=" << rs.fallback_passes
                << " zero_cand_reappear=" << rs.zero_cand_reappear << '\n';
    }
    const auto& fence_lookup = axiom::BucketMetadata::Fence();
    std::cerr << "[axiom-fence-lookup] calls="
              << fence_lookup.calls.load(std::memory_order_relaxed)
              << " restart_calls="
              << fence_lookup.restart_calls.load(std::memory_order_relaxed)
              << " restart_decode_failures="
              << fence_lookup.restart_decode_failures.load(
                     std::memory_order_relaxed)
              << " legacy_cache_hits="
              << fence_lookup.chunk_hits.load(std::memory_order_relaxed)
              << " legacy_cache_misses="
              << fence_lookup.chunk_misses.load(std::memory_order_relaxed)
              << " separators_compared="
              << fence_lookup.seps_walked.load(std::memory_order_relaxed)
              << '\n';
    if (routing_requires_reopen) {
      std::cerr << "[axiom-routing-final] state=rollback-requires-reopen "
                   "metrics_suppressed=1 durable_sources_retained=1\n";
    } else if (auto* trl = db_->GetTRLMap()) {
      const auto mb = trl->GetMemoryBreakdown();
      const uint64_t physical_routes = mb.entries > mb.duplicate_entries
          ? mb.entries - mb.duplicate_entries : mb.entries;
      const uint64_t distinct_hashes = trl->GetDistinctHashEstimate();
      const uint64_t logical_route_bytes = mb.buffer_cap_bytes + mb.table_bytes
          + mb.seg_slack_bytes + mb.lock_bytes;
      const uint64_t rinne_rss_bytes =
          settled_process_memory.RinneTotal().rss_kib * 1024;
      const auto route_memory = db_->GetRouteTransientMemoryStats();
      const bool route_sum_valid = settled_process_memory.valid &&
          mb.topology_allocation_bytes <= UINT64_MAX - rinne_rss_bytes &&
          route_memory.scratch_reserved_live_bytes <=
              UINT64_MAX - rinne_rss_bytes - mb.topology_allocation_bytes;
      const uint64_t route_bytes = route_sum_valid
          ? rinne_rss_bytes + mb.topology_allocation_bytes +
                route_memory.scratch_reserved_live_bytes
          : 0;
      const auto fences = db_->GetFenceMemory();
      const auto bucket_metadata = axiom::GetBucketMetadataHeapStats();
      const uint64_t run_metadata_io_allocation_bytes =
          axiom::GetTrackedHeapSnapshot()
              .Get(axiom::TrackedHeapTag::kRunMetadataIo)
              .current_chunk_bytes;
      const bool allin_sum_valid = route_sum_valid &&
          bucket_metadata.current_chunk_bytes <= UINT64_MAX - route_bytes &&
          run_metadata_io_allocation_bytes <=
              UINT64_MAX - route_bytes -
                  bucket_metadata.current_chunk_bytes;
      const uint64_t bytes_with_fences = allin_sum_valid
          ? route_bytes + bucket_metadata.current_chunk_bytes +
                run_metadata_io_allocation_bytes
          : 0;
      const double route_bpe = physical_routes
          ? 8.0 * static_cast<double>(route_bytes) / physical_routes : 0.0;
      const double fence_bpe = physical_routes
          ? 8.0 * static_cast<double>(
                bucket_metadata.current_chunk_bytes +
                run_metadata_io_allocation_bytes) / physical_routes : 0.0;
      const double logical_fence_bpe = physical_routes
          ? 8.0 * static_cast<double>(fences.total) / physical_routes : 0.0;
      const double allin_bpe = physical_routes
          ? 8.0 * static_cast<double>(bytes_with_fences) / physical_routes
          : 0.0;
      std::cerr << std::setprecision(9)
                << "[axiom-routing-memory] bytes=" << route_bytes
                << " bytes_without_fences=" << route_bytes
                << " physical_accounting_valid="
                << (allin_sum_valid ? 1 : 0)
                << " numerator=rinne-smaps-rss+topology-physical-footprint+route-scratch-reserved"
                << " allin_numerator=route-numerator+bucket-metadata-malloc-chunk-footprint+run-metadata-io-malloc-chunk-footprint"
                << " rinne_rss_bytes=" << rinne_rss_bytes
                << " topology_allocation_bytes="
                << mb.topology_allocation_bytes
                << " topology_malloc_allocation_bytes="
                << mb.topology_malloc_allocation_bytes
                << " route_scratch_reserved_bytes="
                << route_memory.scratch_reserved_live_bytes
                << " route_scratch_reserved_peak_bytes="
                << route_memory.scratch_reserved_peak_bytes
                << " route_map_debt_reserved_bytes="
                << route_memory.map_debt_reserved_live_bytes
                << " route_map_debt_reserved_peak_bytes="
                << route_memory.map_debt_reserved_peak_bytes
                << " route_map_transient_reserved_bytes="
                << route_memory.map_transient_reserved_live_bytes
                << " route_map_transient_reserved_peak_bytes="
                << route_memory.map_transient_reserved_peak_bytes
                << " route_gate_reserved_bytes="
                << route_memory.gate_reserved_live_bytes
                << " route_gate_reserved_peak_bytes="
                << route_memory.gate_reserved_peak_bytes
                << " map_reservations_in_numerator=0"
                << " chunk_segment_requested_bytes="
                << mb.chunk_segment_requested_bytes
                << " chunk_segment_allocation_bytes="
                << mb.chunk_segment_allocation_bytes
                << " chunk_segment_allocator_overhead_bytes="
                << mb.chunk_segment_allocator_overhead_bytes
                << " chunk_directory_requested_bytes="
                << mb.chunk_directory_requested_bytes
                << " chunk_directory_allocation_bytes="
                << mb.chunk_directory_allocation_bytes
                << " chunk_directory_allocator_overhead_bytes="
                << mb.chunk_directory_allocator_overhead_bytes
                << " lock_requested_bytes=" << mb.lock_bytes
                << " lock_allocation_bytes=" << mb.lock_allocation_bytes
                << " lock_allocator_overhead_bytes="
                << mb.lock_allocator_overhead_bytes
                << " migration_authority_requested_bytes="
                << mb.migration_authority_requested_bytes
                << " migration_authority_allocation_bytes="
                << mb.migration_authority_allocation_bytes
                << " migration_authority_allocator_overhead_bytes="
                << mb.migration_authority_allocator_overhead_bytes
                << " migration_retirement_requested_bytes="
                << mb.migration_retirement_requested_bytes
                << " migration_retirement_allocation_bytes="
                << mb.migration_retirement_allocation_bytes
                << " migration_retirement_allocator_overhead_bytes="
                << mb.migration_retirement_allocator_overhead_bytes
                << " migration_old_segments_detached="
                << mb.migration_old_segments_detached
                << " migration_old_segment_bytes_detached="
                << mb.migration_old_segment_bytes_detached
                << " logical_route_allocation_bytes=" << logical_route_bytes
                << " logical_fence_bytes=" << fences.total
                << " fence_encoded_bytes=" << fences.compressed_chunk_seps
                << " fence_overhead_bytes="
                << (fences.total >= fences.compressed_chunk_seps
                        ? fences.total - fences.compressed_chunk_seps : 0)
                << " fence_inter_chunk_bytes=" << fences.inter_chunk_seps
                << " fence_pointer_bytes=" << fences.fence_pointers_raw
                << " fence_bitmap_bytes=" << fences.valid_bitmaps
                << " fence_sstable_id_bytes=" << fences.sstable_ids
                << " fence_chunk_struct_bytes=" << fences.chunk_structs
                << " fence_chunks="
                << fences.restart_chunks + fences.legacy_chunks
                << " fence_buckets=" << fences.buckets
                << " bucket_metadata_requested_bytes="
                << bucket_metadata.current_requested_bytes
                << " bucket_metadata_usable_bytes="
                << bucket_metadata.current_usable_bytes
                << " bucket_metadata_allocation_bytes="
                << bucket_metadata.current_chunk_bytes
                << " bucket_metadata_allocations="
                << bucket_metadata.current_allocations
                << " bucket_metadata_fence_image_requested_bytes="
                << bucket_metadata.current_fence_image_requested_bytes
                << " bucket_metadata_fence_image_usable_bytes="
                << bucket_metadata.current_fence_image_usable_bytes
                << " bucket_metadata_fence_image_allocation_bytes="
                << bucket_metadata.current_fence_image_chunk_bytes
                << " bucket_metadata_unique_fence_images="
                << bucket_metadata.current_fence_images
                << " run_metadata_io_allocation_bytes="
                << run_metadata_io_allocation_bytes
                << " bytes_with_fences=" << bytes_with_fences
                << " physical_routes=" << physical_routes
                << " distinct_hashes=" << distinct_hashes
                << " bpe_physical_route=" << route_bpe
                << " bpe_without_fences=" << route_bpe
                << " fence_bpe_physical=" << fence_bpe
                << " logical_fence_bits_per_route=" << logical_fence_bpe
                << " bpe_with_fences=" << allin_bpe
                << " buffer_used_bytes=" << mb.buffer_used_bytes
                << " buffer_cap_bytes=" << mb.buffer_cap_bytes
                << " table_bytes=" << mb.table_bytes
                << " segment_slack_bytes=" << mb.seg_slack_bytes
                << " lock_bytes=" << mb.lock_bytes
                << " duplicate_entries=" << mb.duplicate_entries
                << " fences_included=0 paired_fence_accounting=1"
                << " fence_numerator=bucket-metadata-malloc-chunk-footprint+run-metadata-io-malloc-chunk-footprint"
                << " migrating="
                << (mb.migrating ? 1 : 0)
                << " migration_walk_flips=" << mb.mig_flips_walk << '\n';
      for (const auto& level : trl->GetLevelLayout()) {
        std::cerr << "[axiom-routing-level] level=" << level.levelIdx
                  << " entries=" << trl->GetLevelPackedEntryCount(level.levelIdx)
                  << " bsp=" << static_cast<unsigned>(level.cfg.bitSpacePower)
                  << " lookahead=" << static_cast<unsigned>(level.cfg.lookaheadBits)
                  << " contract_k="
                  << static_cast<unsigned>(level.cfg.bitSpacePower + level.cfg.lookaheadBits)
                  << " packed_bpe=" << level.bitsPerEntry
                  << " value_width_min=" << static_cast<unsigned>(level.minValueWidth)
                  << " value_width_max=" << static_cast<unsigned>(level.maxValueWidth)
                  << " chunks=" << level.chunkCount << '\n';
      }

      // Existing-key YCSB reads can measure wasted disk probes, but they do not
      // directly measure a filter's negative-query FPR. Probe a disjoint key
      // namespace after quiescence and report P(any candidate) separately from
      // E[candidate count]. One million probes gives a roughly +/-0.04 percentage
      // point 95% interval around a 5% FPR.
      constexpr uint64_t kNegativeProbes = 1000000;
      uint64_t positive = 0;
      uint64_t candidates = 0;
      for (uint64_t i = 0; i < kNegativeProbes; ++i) {
        const std::string key = "__axiom_ycsb_absent_probe__" + std::to_string(i);
        const auto found = trl->Get(
            reinterpret_cast<const uint8_t*>(key.data()), key.size());
        positive += !found.empty();
        candidates += found.size();
      }
      std::cerr << "[axiom-routing-fpr] negative_probes=" << kNegativeProbes
                << " queries_with_candidate=" << positive
                << " false_candidates=" << candidates
                << " query_fpr=" << static_cast<double>(positive) / kNegativeProbes
                << " mean_false_candidates="
                << static_cast<double>(candidates) / kNegativeProbes << '\n';
      std::cerr << "[axiom-trl-drain] " << trl->DrainDiagString() << '\n';
    }
    // Keep allocator commitment separate from TRLMap's logical route-byte
    // ledger.  In the Rinne arm this exposes active and ghost slabs; malloc
    // arms should report no Rinne pool and are measured by /proc instead.
    std::cerr << "[axiom-rinne-pool] live-at-cleanup\n";
    rinne_dump_pool_stats();
    memory_ledger.PrintAndClose();
    db_.reset();
    pool_mount_.reset();
  }
}

DB::Status AxiomDB::Read(const std::string&, const std::string& key,
                         const std::vector<std::string>* wanted, std::vector<Field>& result) {
  std::vector<uint8_t> raw; std::error_code ec;
  if (!db_->Get(reinterpret_cast<const uint8_t*>(key.data()), key.size(), raw, ec)) {
    (ec ? read_get_error_count_ : read_not_found_count_)
        .fetch_add(1, std::memory_order_relaxed);
    if (debug_misses_) {
      const uint32_t miss = debug_miss_count_.fetch_add(1, std::memory_order_relaxed);
      if (miss < 16) {
        std::lock_guard<std::mutex> debug_lock(debug_log_mu_);
        std::ostringstream key_hex;
        key_hex << std::hex << std::setfill('0');
        for (unsigned char byte : key)
          key_hex << std::setw(2) << static_cast<unsigned>(byte);
        std::cerr << "[axiom-ycsb-miss] n=" << miss
                  << " kind=" << (ec ? "get-error" : "not-found")
                  << " key_hex=" << key_hex.str() << " "
                  << (miss == 0
                          ? db_->DebugFailureSnapshot(
                                reinterpret_cast<const uint8_t*>(key.data()),
                                key.size())
                          : db_->DebugProbeKey(
                                reinterpret_cast<const uint8_t*>(key.data()),
                                key.size()))
                  << '\n';
      }
    }
    return ec ? kError : kNotFound;
  }
  std::vector<Field> all;
  if (!Decode(raw, all)) {
    read_decode_error_count_.fetch_add(1, std::memory_order_relaxed);
    if (debug_misses_) {
      const uint32_t miss = debug_miss_count_.fetch_add(1, std::memory_order_relaxed);
      if (miss < 16) {
        std::lock_guard<std::mutex> debug_lock(debug_log_mu_);
        std::ostringstream key_hex, raw_hex;
        key_hex << std::hex << std::setfill('0');
        raw_hex << std::hex << std::setfill('0');
        for (unsigned char byte : key)
          key_hex << std::setw(2) << static_cast<unsigned>(byte);
        for (size_t i = 0; i < std::min<size_t>(raw.size(), 32); ++i)
          raw_hex << std::setw(2) << static_cast<unsigned>(raw[i]);
        std::cerr << "[axiom-ycsb-miss] n=" << miss
                  << " kind=decode-error key_hex=" << key_hex.str()
                  << " raw_bytes=" << raw.size()
                  << " raw_prefix=" << raw_hex.str() << " "
                  << (miss == 0
                          ? db_->DebugFailureSnapshot(
                                reinterpret_cast<const uint8_t*>(key.data()),
                                key.size())
                          : db_->DebugProbeKey(
                                reinterpret_cast<const uint8_t*>(key.data()),
                                key.size()))
                  << '\n';
      }
    }
    return kError;
  }
  if (!wanted) result = std::move(all);
  else for (const auto& f : all) for (const auto& name : *wanted) if (f.name == name) result.push_back(f);
  return kOK;
}

DB::Status AxiomDB::Insert(const std::string&, const std::string& key, std::vector<Field>& values) {
  const std::string raw = Encode(values);
  const auto ec = db_->Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                           reinterpret_cast<const uint8_t*>(raw.data()), raw.size());
  return ec ? kError : kOK;
}

DB::Status AxiomDB::Update(const std::string& table, const std::string& key, std::vector<Field>& values) {
  const int field_count = std::stoi(props_->GetProperty(CoreWorkload::FIELD_COUNT_PROPERTY,
                                                        CoreWorkload::FIELD_COUNT_DEFAULT));
  if (static_cast<int>(values.size()) == field_count) return Insert(table, key, values);
  std::vector<Field> current;
  const Status status = Read(table, key, nullptr, current);
  if (status != kOK) return status;
  for (const auto& replacement : values) {
    bool found = false;
    for (auto& old : current) if (old.name == replacement.name) { old.value = replacement.value; found = true; break; }
    if (!found) current.push_back(replacement);
  }
  return Insert(table, key, current);
}

DB::Status AxiomDB::Scan(const std::string&, const std::string& key, int record_count,
                         const std::vector<std::string>* wanted,
                         std::vector<std::vector<Field>>& result) {
  if (record_count <= 0) return kOK;
  // Reused per thread: no per-scan vector allocation for the record list
  // itself; the Field strings YCSB requires are unavoidable and identical for
  // every binding.
  static thread_local axiom::Database::ScanBuffer records;
  std::error_code ec;
  if (!db_->Scan(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                 static_cast<size_t>(record_count), records, ec)) {
    scan_error_count_.fetch_add(1, std::memory_order_relaxed);
    return kError;
  }
  result.clear();
  result.reserve(records.entries.size());
  static thread_local std::vector<uint8_t> value_bytes;
  for (size_t i = 0; i < records.entries.size(); ++i) {
    value_bytes.assign(records.Value(i),
                       records.Value(i) + records.entries[i].value_len);
    std::vector<Field> all;
    if (!Decode(value_bytes, all)) {
      scan_decode_error_count_.fetch_add(1, std::memory_order_relaxed);
      return kError;
    }
    if (!wanted) {
      result.push_back(std::move(all));
    } else {
      std::vector<Field> picked;
      for (const auto& f : all)
        for (const auto& name : *wanted)
          if (f.name == name) picked.push_back(f);
      result.push_back(std::move(picked));
    }
  }
  scan_count_.fetch_add(1, std::memory_order_relaxed);
  scan_items_.fetch_add(records.entries.size(), std::memory_order_relaxed);
  return kOK;
}
DB::Status AxiomDB::Delete(const std::string&, const std::string&) { return kNotImplemented; }
DB* NewAxiomDB() { return new AxiomDB; }
namespace { const bool registered = DBFactory::RegisterDB("axiom", NewAxiomDB); }
}
