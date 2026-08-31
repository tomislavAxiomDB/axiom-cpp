#include "memory_ledger.h"

#include "database.h"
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
  uint64_t migration_flips = 0;
  bool fence_stable = false;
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
  RoutingLogical routing;
  uint64_t malloc_arena = 0;
  uint64_t malloc_mmap = 0;
  uint64_t malloc_inuse = 0;
  uint64_t malloc_free = 0;
};

void AppendUsageHeader(std::ostream& out, const char* prefix) {
  out << '\t' << prefix << "_rss_kib"
      << '\t' << prefix << "_va_kib";
}

void AppendUsage(std::ostream& out, const axiom::VmaMemoryUsage& usage) {
  out << '\t' << usage.rss_kib << '\t' << usage.virtual_kib;
}

std::string Header() {
  std::ostringstream out;
  out << "sequence\tunix_ms\telapsed_ms\tcapture_ms\tlabel"
      << "\tvmrss_before_kib\tvmrss_after_kib\tvmhwm_kib\tvmsize_kib"
      << "\trssanon_kib\trssfile_kib\trssshmem_kib\tthreads"
      << "\tsmaps_rss_kib\tsmaps_pss_kib\tsmaps_anonymous_kib"
      << "\tsmaps_private_dirty_kib\tvmrss_smaps_gap_kib";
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
  AppendUsageHeader(out, "axiom_reader_buffers");
  AppendUsageHeader(out, "axiom_other");
  AppendUsageHeader(out, "heap");
  AppendUsageHeader(out, "thread_stacks");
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
      << "\trecycled_memtable_slab_bytes\tmemtable_reserved_now"
      << "\tmemtable_reserved_peak\tmemtable_live_reservations"
      << "\tmemtable_peak_live_reservations"
      << "\trouting_bytes\trouting_bytes_with_fences"
      << "\trouting_entries\trouting_physical_routes"
      << "\trouting_duplicate_entries\trouting_staging_entries"
      << "\trouting_retiring_entries\trouting_buffer_used_bytes"
      << "\trouting_buffer_cap_bytes\trouting_staging_buffer_cap_bytes"
      << "\trouting_table_bytes\trouting_main_table_bytes"
      << "\trouting_staging_table_bytes\trouting_empty_table_bytes"
      << "\trouting_segment_slack_bytes\trouting_lock_bytes"
      << "\trouting_migration_flips\trouting_migrating"
      << "\trouting_fence_stable\tfence_total_bytes"
      << "\tfence_encoded_bytes\tfence_inter_chunk_bytes"
      << "\tfence_pointer_bytes\tfence_bitmap_bytes"
      << "\tfence_sstable_id_bytes\tfence_chunk_struct_bytes"
      << "\tfence_buckets\tmalloc_arena\tmalloc_mmap\tmalloc_inuse"
      << "\tmalloc_free";
  return out.str();
}

std::string Row(const LedgerSnapshot& s) {
  const auto rinne_physical = s.process.RinneTotal();
  const auto axiom_physical = s.process.AxiomMappedTotal();
  const int64_t rss_gap = static_cast<int64_t>(s.proc_after.vm_rss_kib) -
                          static_cast<int64_t>(s.process.total.rss_kib);
  const auto& r = s.rinne;
  const auto& m = s.memtables;
  const auto& p = s.pipeline;
  const auto& route = s.routing;
  const auto& f = s.fences;
  std::ostringstream out;
  out << s.sequence << '\t' << s.unix_ms << '\t' << s.elapsed_ms << '\t'
      << s.capture_ms << '\t' << s.label << '\t'
      << s.proc_before.vm_rss_kib << '\t' << s.proc_after.vm_rss_kib << '\t'
      << s.proc_after.vm_hwm_kib << '\t' << s.proc_after.vm_size_kib << '\t'
      << s.proc_after.rss_anon_kib << '\t' << s.proc_after.rss_file_kib << '\t'
      << s.proc_after.rss_shmem_kib << '\t' << s.proc_after.threads << '\t'
      << s.process.total.rss_kib << '\t' << s.process.total.pss_kib << '\t'
      << s.process.total.anonymous_kib << '\t'
      << s.process.total.private_dirty_kib << '\t' << rss_gap;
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
  AppendUsage(out, s.process.axiom_reader_buffers);
  AppendUsage(out, s.process.axiom_other);
  AppendUsage(out, s.process.heap);
  AppendUsage(out, s.process.thread_stacks);
  AppendUsage(out, s.process.other_anonymous);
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
      << m.recycled_slab_bytes << '\t' << p.current_reserved_bytes << '\t'
      << p.peak_reserved_bytes << '\t' << p.live_reservations << '\t'
      << p.peak_live_reservations
      << '\t' << route.bytes << '\t' << route.bytes_with_fences << '\t'
      << route.entries << '\t' << route.physical_routes << '\t'
      << route.duplicate_entries << '\t' << route.staging_entries << '\t'
      << route.retiring_entries << '\t' << route.buffer_used_bytes << '\t'
      << route.buffer_cap_bytes << '\t' << route.staging_buffer_cap_bytes
      << '\t' << route.table_bytes << '\t' << route.main_table_bytes << '\t'
      << route.staging_table_bytes << '\t' << route.empty_table_bytes << '\t'
      << route.segment_slack_bytes << '\t' << route.lock_bytes << '\t'
      << route.migration_flips << '\t' << (route.migrating ? 1 : 0) << '\t'
      << (route.fence_stable ? 1 : 0) << '\t' << f.total << '\t'
      << f.compressed_chunk_seps << '\t' << f.inter_chunk_seps << '\t'
      << f.fence_pointers_raw << '\t' << f.valid_bitmaps << '\t'
      << f.sstable_ids << '\t' << f.chunk_structs << '\t' << f.buckets
      << '\t' << s.malloc_arena << '\t' << s.malloc_mmap << '\t'
      << s.malloc_inuse << '\t' << s.malloc_free;
  return out.str();
}

void PrintSnapshot(const char* prefix, const LedgerSnapshot& s) {
  if (!s.process.valid) return;
  const auto rinne_physical = s.process.RinneTotal();
  const auto axiom_physical = s.process.AxiomMappedTotal();
  const int64_t gap = static_cast<int64_t>(s.proc_after.vm_rss_kib) -
                      static_cast<int64_t>(s.process.total.rss_kib);
  std::cerr << prefix << " source_label=" << s.label
            << " sequence=" << s.sequence
            << " elapsed_ms=" << s.elapsed_ms
            << " capture_ms=" << s.capture_ms
            << " vmrss_kib=" << s.proc_after.vm_rss_kib
            << " vmhwm_kib=" << s.proc_after.vm_hwm_kib
            << " smaps_rss_kib=" << s.process.total.rss_kib
            << " vmrss_smaps_gap_kib=" << gap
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
            << " heap_rss_kib=" << s.process.heap.rss_kib
            << " thread_stack_rss_kib=" << s.process.thread_stacks.rss_kib
            << " other_anon_rss_kib=" << s.process.other_anonymous.rss_kib
            << " file_rss_kib=" << s.process.file_backed.rss_kib
            << " special_rss_kib=" << s.process.special.rss_kib
            << " logical_routing_bytes=" << s.routing.bytes
            << " logical_fence_bytes=" << s.fences.total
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
            << " malloc_free=" << s.malloc_free << '\n';
}

}  // namespace

struct AxiomMemoryLedger::Impl {
  bool enabled = false;
  uint64_t interval_ms = 0;
  uint64_t sequence = 0;
  std::chrono::steady_clock::time_point started;
  std::chrono::steady_clock::time_point next_sample;
  std::ofstream output;
  std::string path;
  LedgerSnapshot peak;
  LedgerSnapshot foreground;
  LedgerSnapshot settled;

  LedgerSnapshot Take(axiom::Database* db, const char* label) {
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
    const auto fences_before = db->GetFenceMemory();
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
#if defined(__GLIBC__)
    const auto malloc = mallinfo2();
    sample.malloc_arena = malloc.arena;
    sample.malloc_mmap = malloc.hblkhd;
    sample.malloc_inuse = malloc.uordblks;
    sample.malloc_free = malloc.fordblks;
#endif
    sample.process = axiom::ReadProcessMemorySnapshot();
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
    if (sample.label == "foreground-end") foreground = sample;
    if (sample.label == "settled") settled = sample;
  }
};

AxiomMemoryLedger::AxiomMemoryLedger() : impl_(std::make_unique<Impl>()) {}
AxiomMemoryLedger::~AxiomMemoryLedger() = default;

void AxiomMemoryLedger::Start(const std::string& path, uint64_t interval_ms) {
  impl_ = std::make_unique<Impl>();
  impl_->enabled = interval_ms != 0;
  impl_->interval_ms = interval_ms;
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
            << " physical_source=smaps logical_overlap=reported-not-summed\n";
}

void AxiomMemoryLedger::MaybeCapture(axiom::Database* db) {
  if (!impl_->enabled || db == nullptr) return;
  const auto now = std::chrono::steady_clock::now();
  if (now < impl_->next_sample) return;
  impl_->Record(impl_->Take(db, "periodic"));
  impl_->next_sample = now + std::chrono::milliseconds(impl_->interval_ms);
}

void AxiomMemoryLedger::Capture(axiom::Database* db, const char* label) {
  if (!impl_->enabled || db == nullptr) return;
  impl_->Record(impl_->Take(db, label));
}

void AxiomMemoryLedger::PrintAndClose() {
  if (!impl_->enabled) return;
  if (impl_->output) {
    impl_->output.flush();
    impl_->output.close();
  }
  PrintSnapshot("[axiom-memory-ledger-peak]", impl_->peak);
  PrintSnapshot("[axiom-memory-ledger-foreground]", impl_->foreground);
  PrintSnapshot("[axiom-memory-ledger-settled]", impl_->settled);
  std::cerr << "[axiom-memory-ledger] state=complete samples="
            << impl_->sequence << " path="
            << (impl_->path.empty() ? "log-only" : impl_->path) << '\n';
}

bool AxiomMemoryLedger::enabled() const { return impl_->enabled; }

}  // namespace ycsbc
