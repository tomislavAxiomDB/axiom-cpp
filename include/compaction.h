#ifndef COMPACTION_H
#define COMPACTION_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <system_error>
#include <optional>
#include "bucket_metadata.h"
#include "memtable_budget.h"

namespace axiom {

class TRLMap;
class BucketIdAllocator;
class FileNumberAllocator;
class Memtable;
class MemtableBudgetController;
class FlushSortExecutor;
class CompactionExecutor;
class OptionalCompactionIo;
class VersionRetention;

// A sealed, still-memory-resident generation consumed directly by a
// size-tiered promotion. Inputs must be ordered oldest to newest. The merge
// re-witnesses these records into the output run, but (unlike disk inputs)
// never attempts to retire a source route because no L0 route was published
// for them.
// FUSED-L0-DISABLED (2026-11-03): only fused L0 promotion passed memory inputs;
// with it commented out, CompactRuns always receives none.
struct CompactionMemtableInput {
    std::vector<Memtable*> memtables;
    uint64_t min_seq = 0;
    uint64_t max_seq = 0;
};

// An optional, completely claimed disk source cohort consumed directly into
// the ordinary lower cohort's destination. This may be one full oldest L0
// generation, never memory inputs or multiple generations sharing a level.
// The caller owns every run in both source levels and freezes both until
// commit. No intermediate run/value is
// allocated. Reader/writer and route allowances remain those of the unfused
// lower merge, even when no database-wide workspace gate is configured.
struct CompactionSourceFusion {
    uint32_t upstream_source_level = 0;
    size_t unfused_disk_input_count = 0;
    // Zero preserves full+full fusion. Exact-K carry physically owns K-1
    // lower runs while retaining the K-cursor allowance of the ordinary
    // downstream merge (whose last cursor would be the upstream output).
    size_t lower_disk_input_count = 0;
    // Scan-funded grouping may consume further fully owned disk levels. The
    // caller claims the intervening tiers as well; empty levels buy no budget.
    std::vector<uint32_t> additional_source_levels;
    // Unlike exact-K, a grouped source need not contain K-1 lower runs. The
    // same explicit unfused reader allowance still bounds every input cursor.
    bool grouped = false;
};

// Fold an upstream cohort into one (youngest) destination resident. A free
// EXISTING destination value names the fresh output, or a full destination
// uses a physical generation of the selected stable logical value. All
// other destination values survive; the routing window never expands.
// The caller owns both tiers and their complete immutable input generations.
// Streaming exact provenance replaces the resident value without resetting
// the destination level or borrowing another routing value/reader allowance.
// A fresh-value fold may include an exact-K source carry. In that case
// upstream_disk_input_count includes both claimed source levels; their
// ordinary K-cursor allowance is shared with the additional resident cursor.
struct CompactionDestinationFold {
    uint16_t resident_value = 0;
    size_t upstream_disk_input_count = 0;
    // Engaged: resident_value is a physical run, replaced by a fresh physical
    // generation of this SAME logical value. Other destination values survive.
    std::optional<uint16_t> stable_route_value;
};

// Exact, overflow-safe eligibility arithmetic; byte totals come from immutable
// source metadata/file snapshots validated again under the scheduler claim.
bool UpperCompactionFusionFits(uint64_t upstream_bytes, uint64_t lower_bytes,
                              uint32_t lower_fanout);
size_t UpperCompactionFusionReadChunkBytes(size_t ordinary_inputs,
                                         size_t fused_inputs,
                                         size_t ordinary_chunk_bytes);

// Once-per-range telemetry used to prove that the exact-K buffer policy ran.
// No per-record instrumentation or change to the reader/route memory limits.
uint64_t WeightedCompactionReaderRangeCount();

struct RangeDeletionStats {
    uint64_t whole_run_jobs = 0;
    uint64_t whole_runs = 0;
    uint64_t merge_pages_skipped = 0;
    uint64_t boundary_records_read = 0;
    uint64_t routes_retired = 0;
};
RangeDeletionStats GetRangeDeletionStats();

struct CompactionFragmentCommit {
    BucketMetadata output;
    // Source metadata images after advancing a chunk-safe SST prefix. Empty
    // when this seal did not advance the readable source suffix. A whole-level
    // route epoch publishes these suffixes in memory while deliberately
    // retaining the complete durable source image for crash recovery.
    // The compactor and published database map share each immutable suffix.
    // Keeping one object here avoids a second complete vector image solely for
    // compaction-local frontier tracking.
    std::vector<std::shared_ptr<BucketMetadata>> sources;
    // True only when `sources` were also persisted and their omitted SST
    // prefixes may be unlinked after the reader barrier. False means this is
    // an in-memory visibility trim over still-durable recovery inputs.
    bool retire_source_files = false;
};

// A stable-bottom output already owns one route witness for every key present
// in its resident input.  Such a key needs no relocation work unless this
// compaction must refresh that witness or retire another routed contributor.
// A key absent from the resident always needs a destination witness.  Keeping
// this predicate explicit prevents the merge producer from serializing a
// hash/provenance record that the route worker can only classify as a no-op.
bool BottomRouteMutationRequired(
    bool stable_refresh_active,
    int resident_input_idx,
    const std::vector<size_t>& contributing_input_indexes,
    const std::vector<uint8_t>& routed_inputs);

// Structural shape of a disk-backed exact-route epoch. Optional physical
// input work bounds queued range size; active bodies retain the executor cap.
struct ExternalRouteEpochPlan {
    size_t desired_partitions = 1;
    size_t active_partitions = 1;
};

ExternalRouteEpochPlan PlanExternalRouteEpoch(
    size_t per_job_partitions,
    size_t aggregate_range_workers,
    uint64_t input_bytes = 0);

// All queued ordinals own frontiers/control records; only executing ordinals
// own producer buffers. Overflow returns UINT64_MAX for admission refusal.
uint64_t StreamingRouteFixedBytes(size_t producers, size_t active_producers,
                                 size_t domains, uint64_t extra_per_producer);

struct StreamingRouteDomainPlan {
    unsigned domain_bits = 0;
    size_t domain_count = 0;  // Zero means that no complete mutation fits.
    size_t records_per_buffer = 0;
    uint64_t fixed_bytes = 0;
    uint64_t known_mutation_bytes = 0;
    size_t projected_buffers = 0;
    size_t inner_lanes = 1;
    uint64_t map_headroom_bytes = 0;
};

// Maximize records coalesced per chunk-aligned prefix under the unchanged
// streaming gate. Projection includes exact scratch/debt/fixed-child charges,
// but NOT the data-dependent replacement overlap: dispatch still measures and
// admits that bound. No map scan or item-sized planner workspace is required.
StreamingRouteDomainPlan PlanStreamingRouteDomains(
    uint64_t memory_limit_bytes, size_t producers, size_t active_producers,
    uint64_t extra_per_producer, size_t mask_bytes, bool stable_reuse_possible,
    uint32_t destination_bits_per_entry, uint64_t destination_chunks,
    unsigned maximum_domain_bits, unsigned mutation_chunk_prefix_bits,
    size_t route_workers, bool inner_parallel);

// Runtime geometry for the external exact-route journal. The planner chooses
// the smallest destination-mutation radix which can keep the currently
// configured route workers memory-admissible. Source retirement may use a
// coarser chunk-aligned radix. Both are driven only by this fold's population,
// exact one-bit gate, record representation, and published TRL geometry.
struct ExternalRouteDomainPlan {
    unsigned domain_bits = 0;
    size_t domain_count = 1;
    unsigned retirement_domain_bits = 0;
    size_t retirement_domain_count = 1;
    size_t projected_lanes = 1;
    size_t producer_block_records = 0;
    size_t direct_block_bytes = 0;
    uint64_t producer_staging_bytes_per_partition = 0;
    uint64_t producer_staging_reserved_bytes = 0;
    uint64_t scheduler_metadata_bytes = 0;
    uint64_t extent_index_bytes = 0;
    size_t extent_capacity = 0;
};

ExternalRouteDomainPlan PlanExternalRouteDomains(
    uint64_t route_records_upper_bound,
    uint64_t memory_limit_bytes,
    size_t mask_bytes,
    bool stable_reuse_possible,
    uint32_t destination_bits_per_entry,
    uint64_t destination_chunks,
    unsigned mutation_chunk_prefix_bits,
    unsigned source_chunk_prefix_bits,
    size_t route_workers,
    size_t producer_partitions);

struct ExternalRouteInnerPlan {
    size_t lanes = 1;
    uint64_t scratch_extra_bytes = 0;
    uint64_t map_extra_bytes = 0;
};

// Spend only spare space in the existing gate after admitting a whole journal
// domain. Children share its record arrays and destination debt; their fixed
// scratch and simultaneous map-replacement overlap are charged separately.
// Streaming callers may disable the whole-domain preference and pass their
// per-buffer worker share; the byte/geometry limits are identical either way.
ExternalRouteInnerPlan PlanExternalRouteInnerParallel(
    uint64_t whole_workspace_bytes, uint64_t available_bytes,
    uint64_t map_transient_bytes, size_t count, size_t mask_bytes,
    size_t block_records, unsigned domain_bits,
    unsigned mutation_chunk_prefix_bits, size_t route_workers,
    bool preserve_whole_domain_concurrency = true);

// Runtime-only streaming expansion; domain and record-buffer planning remain
// unchanged. Preserve every currently fundable equal-sized ordinary mutation,
// then round its worker share upward if that per-slot byte envelope pays for
// all additional child scratch and map replacement overlap. The optional
// ordinary-lane witness lets execution report expansion after prefix clamping.
ExternalRouteInnerPlan PlanStreamingRouteInnerParallel(
    uint64_t whole_workspace_bytes, uint64_t available_bytes,
    uint64_t map_transient_bytes, size_t count, size_t mask_bytes,
    size_t block_records, unsigned domain_bits,
    unsigned mutation_chunk_prefix_bits, size_t route_workers,
    size_t* ordinary_lanes = nullptr);

// An eight-lane streaming mutation may expand to sixteen when the active plus
// fundable ready batches cannot fill the existing worker pool. Readiness is
// only a conservative scheduling hint (including this candidate); correctness
// still uses the normal published-frontier and byte gates. Preserve every
// equal-sized slot fundable by PlanStreamingRouteInnerParallel, without a cap.
ExternalRouteInnerPlan PlanElasticStreamingRouteInnerParallel(
    uint64_t whole_workspace_bytes, uint64_t available_bytes,
    uint64_t map_transient_bytes, size_t count, size_t mask_bytes,
    size_t block_records, unsigned domain_bits,
    unsigned mutation_chunk_prefix_bits, size_t route_workers,
    size_t active_batches, size_t ready_batches,
    size_t* ordinary_lanes = nullptr);

// Conservative allocator-visible growth of packed destination entry buffers
// when at most `output_records` routes are inserted across at most
// `destination_chunks` chunks. This includes the TRLMap's four-entry/16-byte
// rounding and Rinne's size-class or committed-page rounding. External route
// admission holds this amount until the matching source domain has retired.
uint64_t RouteDestinationDebtUpperBound(
    uint64_t output_records,
    uint32_t bits_per_entry,
    uint64_t destination_chunks);

// K-way merge of sorted runs and write a single new run (same format as flush).
// Gets output bucket ID from allocator before merging; on success, frees input run IDs
// and registers the new run, then deletes input run files.
//
// data_directory:        Directory for input and output runs
// input_bucket_ids:      One or more bucket IDs to merge (each = one run = one vpmeta + N SSTs)
// bucket_id_allocator:   Allocator; will allocate output ID up front and update on success
// pages_before_flush:    Same as flush
// chunk_num_pages:       Same as flush
// zstd_compression_level: Same as flush (e.g. 1–22)
// trl_map:               Optional; if non-null, updated for the new run
// error:                 Set on failure
// output_tier:           If >= 0, allocate the output bucket ID from this tier's range
//                        (size-tiered compaction); -1 = any free ID (legacy behavior)
// on_output_registered:  Optional; invoked with the output run's metadata after the output
//                        marker is registered but BEFORE input markers/files are removed.
//                        Lets the caller publish the output run (e.g. into its in-memory
//                        bucket metadata map) so readers never observe a window where
//                        neither inputs nor output are visible.
//
// Returns: BucketMetadata for the new run on success, std::nullopt on error.
std::optional<BucketMetadata> CompactRuns(
    const std::string& data_directory,
    const std::vector<std::string>& input_bucket_ids,
    BucketIdAllocator* bucket_id_allocator,
    size_t pages_before_flush,
    size_t chunk_num_pages,
    int zstd_compression_level,
    // Same page-packing policy as FlushMemtables. Readers accept mixed input
    // runs; every output run uses the policy selected for this compaction.
    bool align_small_records,
    TRLMap* trl_map,
    std::error_code& error,
    int output_tier = -1,
    // Restrict the output id to the output tier's low `output_tier_window` ids (0 = whole
    // range). The TRLMap level's valueBits mirrors that tier's current K_t, so an id
    // outside the window would be a route the value field cannot encode.
    uint32_t output_tier_window = 0,
    const std::function<void(const BucketMetadata&)>& on_output_registered = nullptr,
    // TRLMap source level consumed by this merge. Routes for the exact input
    // values are removed progressively after their output pages are sealed.
    int consumed_level_idx = -1,
    // Second source level for the growing-bottom consolidation. It may equal
    // the output level; removal remains value-specific, never level-wide.
    int consumed_level_idx2 = -1,
    // Invoked with the output bucket id immediately after allocation, BEFORE
    // any merging: lets the caller map pending-output -> input runs so reads
    // can redirect routes that already point at the (not yet readable) output.
    // Returning false abandons the untouched output and reports EAGAIN; this
    // lets a database-owned compaction defer while another lazy geometry
    // migration owns the single staging namespace.
    const std::function<bool(const std::string&)>& on_output_allocated = nullptr,
    // Legacy direct-call partition count. Database-owned compactions instead
    // pass a shared CompactionExecutor below: its bounded worker count defines
    // concurrency and this value is retained only as the old-path fallback.
    int merge_partitions = 1,
    // Seal-frontier route transfer:
    // invoked at every output-sstable SEAL with a metadata union snapshot
    // covering all sealed content, after which the merge removes the sealed
    // batches' OLD-generation routes (seal -> publish -> remove; see
    // docs/eager_supersede_design.md). The callback must publish the snapshot
    // so reads resolve the new routes before the old ones disappear.
    const std::function<void(BucketMetadata)>& on_seal_publish = nullptr,
    // A value-less bottom level has one stable routing identity even though
    // replacement SST generations use alternating physical bucket ids.
    std::optional<uint16_t> output_route_value = std::nullopt,
    // Physical resident input id, used only to distinguish resident keys from
    // genuine newcomers while building a bottom replacement.
    std::optional<uint16_t> resident_input_value = std::nullopt,
    // Called after the last input route has been replaced, but before any
    // input file is unlinked. A concurrent database reader uses this barrier
    // to retire old route visibility and drain physical leases on the old
    // generation. This is a lifetime barrier, not a retry path.
    const std::function<void(const std::vector<std::string>&)>&
        on_inputs_quiesce = nullptr,
    // Called immediately before the first authoritative source-route mutation.
    // Paired with on_inputs_quiesce to verify the retirement protocol. The
    // callback must not hold a global lock across merge construction: route
    // publication is internally synchronized and readers acquire physical
    // leases under their owner's short visibility boundary.
    const std::function<void()>& on_route_retirement_begin = nullptr,
    // Exact information width prepared by the database claim preflight for a
    // stable-bottom regeneration. Zero asks a legacy/direct caller to derive
    // the current contract itself. A nonzero prepared value is immutable for
    // this fold; later foreground growth belongs to the next K epoch.
    uint32_t bottom_regeneration_keff = 0,
    // Terminal cancellation is honored only by the exact route-transfer
    // protocol, and only at an alias-closed domain boundary.  At that point
    // the registered output can be rolled back while all source run files and
    // their persistent TRL witnesses are still intact.  Ordinary foreground
    // cancellation is intentionally unsupported: the in-memory route map is
    // reconstructed from those source witnesses on the next open.
    const std::function<bool()>& should_cancel = nullptr,
    // Undo the caller-side publication performed by on_output_registered.
    // Invoked before the canceled output's files and allocator marker retire.
    const std::function<void(const BucketMetadata&)>& on_output_rollback = nullptr,
    // Progressive fragment frontier. CompactRuns invokes this after the output
    // rmeta+marker is durable. Physical source-prefix retirement also requires
    // each trimmed source rmeta to be durable; in-memory-only source views keep
    // the full durable source image unchanged for restart reconstruction.
    // The callback atomically publishes the images. It drains source-reader
    // leases only for physical retirement; CompactRuns may then unlink the
    // corresponding SST prefixes retained outside this ownership transfer.
    const std::function<void(CompactionFragmentCommit&&)>&
        on_fragment_commit = nullptr,
    // Optional sealed generations merged directly after the disk inputs.
    // Their sequence ranges extend the output marker and their records are
    // newer than every disk input. No intermediate L0 run or route exists.
    const std::vector<CompactionMemtableInput>* memory_inputs = nullptr,
    // Reuse the database's bounded flush-sort workers for memory snapshots.
    FlushSortExecutor* sort_executor = nullptr,
    // Cooperative merge executor. When present, one logical merge is divided
    // at weighted on-disk chunk boundaries and every range is pulled from this
    // database-wide bounded pool. Fragment completion order is arbitrary;
    // assembly, publication, and source retirement remain key-order exact.
    CompactionExecutor* compaction_executor = nullptr,
    // Borrow the database's immutable published source image. CompactRuns
    // shares that immutable image directly, avoiding both load_from_disk and a
    // second complete vector image. Progressive source publication replaces
    // this pointer with a shared suffix as its frontier advances.
    const std::function<std::shared_ptr<const BucketMetadata>(
        const std::string&)>& input_metadata_lookup = nullptr,
    // Database-wide resident gate shared with live memtable generations.
    // Exact external-route folds reserve their reader, writer, and route
    // workspace here before allocating it, preventing independent bounded
    // subsystems from stacking into an unbounded process high-water mark.
    MemtableBudgetController* shared_memory_budget = nullptr,
    // Opt-in upper-only two-cohort fusion. Both complete source generations
    // remain durable until terminal commit; streaming provenance retires only
    // their owned values. Unsupported legacy/nonstreaming callers reject it.
    const CompactionSourceFusion* source_fusion = nullptr,
    // Fresh-value consolidation into a two-slot destination. Mutually
    // exclusive with source fusion, memory inputs, and stable-bottom identity.
    const CompactionDestinationFold* destination_fold = nullptr,
    // Optional foreground-funded jobs only. Every range drains its queued I/O
    // before returning; the caller retains this object through that barrier.
    OptionalCompactionIo* optional_io = nullptr,
    // Complete above-bottom disk cohort -> fresh value in the SAME tier.
    // Exact streaming provenance retires old values; never reset that level.
    // No extra logical slot, full-destination generation, or live TRL reads.
    bool same_tier_coalescence = false,
    // Range-dispatch pacing (CompactionExecutor::RunGated): ranges after the
    // first start only when the gate admits them. Never changes work class.
    const std::function<bool(size_t submitted, size_t running, size_t total)>*
        range_dispatch_gate = nullptr,
    // The I/O gate above paces this merge's bytes; true keeps the merge in
    // the executor's REQUIRED class (a gated required merge is not optional).
    bool io_gate_required_work = false,
    // Exclusive sequence boundary below which no snapshot, outside run,
    // memtable or unfinished writer can hold an older version. Zero disables
    // reclamation. The Database supplies this only for a bottom compaction.
    uint64_t tombstone_gc_before = 0,
    FileNumberAllocator* file_numbers = nullptr,
    const VersionRetention* retention = nullptr,
    const class MergeOperatorRegistry* merge_operators = nullptr,
    const class CompactionFilterRegistry* compaction_filters = nullptr,
    // Explicit maintenance of a complete non-L0 cohort in its existing tier,
    // including a single bottom run. Reuse one logical value through a fresh
    // physical generation; exact streaming retirement preserves the level.
    // The caller claims the entire tier and supplies publication callbacks.
    bool rewrite_cohort = false,
    // Retain this admitted reservation after terminal failure until the
    // partially mutated routing map physically retires. Must not throw.
    const std::function<void(MemtableBudgetController::WorkspaceReservation&&)>&
        retain_terminal_workspace = nullptr);

// First key of an sstable file (partition-splitter source; empty on error).
std::vector<uint8_t> SstableFirstKey(const std::string& sst_path, uint32_t record_format = 1, uint32_t page_format = 1);

}  // namespace axiom

#endif  // COMPACTION_H
