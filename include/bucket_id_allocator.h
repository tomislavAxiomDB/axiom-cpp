#ifndef BUCKET_ID_ALLOCATOR_H
#define BUCKET_ID_ALLOCATOR_H

#include <cstdint>
#include <string>
#include <vector>
#include <set>
#include <map>
#include <system_error>
#include <mutex>
#include <optional>

namespace axiom {

// Allocates bucket IDs from a bounded pool [0, max_bucket_id] and persists recency
// via marker files: bucket-<id>-<min_seq>-<max_seq>.marker (filename only; no content).
// Recency = newest first = sort by max_seq descending.
//
// Tiers (size-tiered compaction): the ID space is partitioned into disjoint
// per-tier ranges. Logical order need not equal physical-ID order: geometric
// deepening appends fresh IDs but can publish their range at any logical
// position. A replacement generation belongs to its bound logical route's tier.
// L0 runs draw from tier 0; compaction outputs draw from an explicit tier.
class BucketIdAllocator {
  friend struct DatabaseSequenceReadTestPeer;
public:
  // A live run described for tier scheduling.
  struct TierRun {
    uint32_t id;
    uint64_t min_seq;
    uint64_t max_seq;
    std::optional<uint64_t> generation_seq;
    std::optional<uint32_t> generation_slot;
    // Number of consecutive logical MemtableSet slots represented by this
    // physical L0 run.  Ordinary flushes use one; coalesced flushes use more.
    uint32_t generation_span = 1;
    uint32_t route_value = UINT32_MAX;
    uint64_t file_number = 0;
  };

  // data_directory: where marker files live (e.g. same as DB data dir).
  // max_bucket_id: inclusive upper bound; valid IDs are 0..max_bucket_id (e.g. (1<<valueBits)-1).
  // tier_ranges: inclusive [lo, hi] ID range per logical tier, disjoint and
  // within [0, max_bucket_id]. Physical order is not required. Empty means one
  // tier covering the whole space.
  BucketIdAllocator(const std::string& data_directory, uint32_t max_bucket_id,
                    std::vector<std::pair<uint32_t, uint32_t>> tier_ranges = {});

  // Scan data_directory for *.marker files, build recency and free set.
  // Removes orphan markers (marker exists but no .vpmeta for that bucket).
  // Returns false on error (ec set).
  bool Load(std::error_code& ec);

  // Startup-only scheduling normalization, after Load and before producers.
  // Close holes in recovered L0 generations without rewriting durable slots,
  // marker sequence ranges, IDs, data, or routes. A physical routing range
  // containing multiple generations is rejected without mutation: combining
  // those ages would make whole-run recency and whole-level retirement unsafe.
  // The next ordinal then starts beyond all recovered closed generations.
  bool CloseRecoveredL0Cohorts(uint32_t runs_per_generation,
                               uint32_t max_generations,
                               std::error_code& ec);

  // Runtime counterpart for one sealed generation. The caller proves that no
  // active/queued/flushing memory owner can append to it. Incomplete allocated
  // runs defer closure (false with no error); invalid ownership fails without
  // mutation. Normalization is in memory only and allocates no scratch state.
  bool CloseSealedL0Cohort(uint64_t generation, uint32_t runs_per_generation,
                           uint32_t max_generations, std::error_code& ec);
  // Bounded, allocation-free walk of actual live generations (including
  // incomplete runs), never the potentially long historical generation clock.
  std::optional<uint64_t> L0GenerationAtOrAfter(uint64_t first) const;

  // Allocate a bucket ID and seq for a new L0 run (from tier 0's range). Creates marker
  // bucket-<id>-<seq>-<seq>.marker.
  // Does NOT increment next_seq; caller must call NotifyL0Complete(id) when the L0 run finishes.
  // Returns (bucket_id string e.g. "bucket-5", seq). On failure returns ("", 0) and sets ec.
  // A new logical generation prefers its modulo range, but may use another
  // wholly free range. Siblings retain that binding until the entire cohort
  // retires. Logical age/slot are persisted separately from the physical ID.
  std::string AllocateForL0(uint64_t min_op_seq, uint64_t max_op_seq,
                            uint64_t generation_seq, uint32_t generation_slot,
                            uint32_t generation_span,
                            uint32_t runs_per_generation,
                            uint32_t max_generations, std::error_code& ec,
                            uint64_t file_number = 0, bool defer_marker = false);

  // Commit an ingestion reservation only after every run file is durable.
  // A false result after rename is ambiguous: published is then true and
  // the caller must preserve the complete run for recovery.
  bool CommitL0(uint32_t bucket_id, bool& published, std::error_code& ec);

  // Call when an L0 run has completed (advances next_seq and marks the run complete,
  // making it eligible for tier compaction scheduling).
  void NotifyL0Complete(uint32_t bucket_id);

  // Reserve a bucket ID for a new run (e.g. compaction output). Does not create a marker.
  // Caller must call RegisterCompactedRun(id, min_seq, max_seq) after the run is written.
  // Returns bucket ID string (e.g. "bucket-5") or empty string and sets ec on failure.
  // Draws from the whole free pool (any tier).
  std::string AllocateBucket(std::error_code& ec);

  // Like AllocateBucket, but restricted to the given tier's ID range.
  // `window` > 0 restricts allocation to the tier's LOW `window` ids (0 = whole range).
  // Callers use it to keep ids inside what the TRLMap level's current valueBits can name.
  std::string AllocateBucketInTier(uint32_t tier, std::error_code& ec, uint32_t window = 0);

  // A spare PHYSICAL generation of an existing value. It does not enlarge the
  // routing window. The caller exclusively owns replacement of that value.
  // A complete manual rewrite uses detached IDs above all tier ranges, so a
  // full logical tier can be replaced without consuming another routing slot.
  std::string AllocateRunGeneration(uint32_t tier, uint16_t route_value,
                                    std::error_code& ec, bool detached = false);
  uint32_t RouteValue(uint32_t physical) const;

  // Tier of the live/reserved generation's route, otherwise of the numeric ID.
  int TierOfBucket(uint32_t bucket_id) const;

  // Number of configured tiers (>= 1; 1 when no explicit ranges were given).
  size_t NumTiers() const;

  // Cold geometry publication owns one exact future routing range. No lock
  // survives preparation; detached generations skip the reserved identities.
  class TierExpansion {
  public:
    TierExpansion() = default;
    TierExpansion(const TierExpansion&) = delete;
    TierExpansion& operator=(const TierExpansion&) = delete;
    TierExpansion(TierExpansion&& other) noexcept;
    TierExpansion& operator=(TierExpansion&&) = delete;
    ~TierExpansion();
    explicit operator bool() const noexcept { return owner_ != nullptr; }
    // Call before attempting the durable routing record. Even a failed append
    // can be durable, so unwind must quarantine this range until reconstruction.
    void MayBeDurable() noexcept { keep_ = true; }
    uint32_t Commit() noexcept;
  private:
    friend class BucketIdAllocator;
    TierExpansion(BucketIdAllocator* owner, uint32_t logical, uint32_t lo, uint32_t hi)
        : owner_(owner), logical_(logical), lo_(lo), hi_(hi) {}
    BucketIdAllocator* owner_ = nullptr;
    uint32_t logical_ = 0, lo_ = 0, hi_ = 0;
    bool keep_ = false;
  };
  TierExpansion PrepareTierExpansion(uint32_t logical_tier, uint32_t range_size,
                                     std::error_code& error);

  // Append a new tier owning the next range_size IDs past the current maximum
  // (size-tiered growth: tiers materialize as merges promote past the deepest
  // level). Returns the new tier's index. The caller must make the matching
  // TRLMap level routable BEFORE allocating from this tier.
  uint32_t AddTier(uint32_t range_size);

  // Append a fresh physical ID range, but publish it at `logical_tier` in the
  // tier order. Existing ranges retain their immutable physical IDs and only
  // move logically. Returns the inserted logical tier index, or UINT32_MAX for
  // an invalid position/range or exhausted uint32 ID space.
  uint32_t InsertTierAt(uint32_t logical_tier, uint32_t range_size);

  // Append a fresh physical ID range, but insert it immediately before the
  // logical bottom tier.  Geometric deepening must leave the stable bottom's
  // existing IDs untouched while adding a new graded tier above it.  Returns
  // the inserted logical tier index, or UINT32_MAX when no bottom exists or
  // the uint32 ID space cannot hold the requested range.
  uint32_t InsertTierBeforeBottom(uint32_t range_size);

  // Inclusive [lo, hi] bucket-ID range owned by a tier.
  std::pair<uint32_t, uint32_t> TierRange(uint32_t tier) const;

  // Complete runs whose logical routes fall in the given tier, oldest first
  // (max_seq ascending). Runs still being written are excluded.
  std::vector<TierRun> GetCompleteRunsInTier(uint32_t tier) const;
  size_t GetPhysicalRunCountInTier(uint32_t tier) const;
  // Logical run positions occupied by all physical runs in a tier.  This is
  // identical to the physical count outside L0; in L0 a coalesced run can
  // represent several consecutive MemtableSet positions.
  size_t GetLogicalRunCountInTier(uint32_t tier) const;
  uint64_t NextL0SetOrdinal(uint32_t slots_per_generation) const;

  // Release a reserved bucket ID (e.g. compaction failed after AllocateBucket). Puts ID back in free set.
  void ReleaseBucket(uint32_t bucket_id);

  // Register a compacted run: create marker bucket-<id>-<min_seq>-<max_seq>.marker.
  // bucket_id must be free or reserved via AllocateBucket().
  // Returns false on error (ec set).
  bool RegisterCompactedRun(uint32_t bucket_id, uint64_t min_seq, uint64_t max_seq,
                            std::error_code& ec, bool complete = true,
                            std::optional<uint16_t> route_value = std::nullopt,
                            uint64_t file_number = 0);

  // Make an incrementally published output eligible for normal tier
  // selection after its final seal. A crash forgets only this scheduling bit;
  // the durable marker remains a complete readable fragment on recovery.
  void NotifyCompactedRunComplete(uint32_t bucket_id);

  // Atomically withdraw consumed runs from compaction selection without yet
  // freeing their IDs or discarding their sequence metadata.  This is the
  // retirement boundary: files may be quiesced/unlinked only after it.  Keeping
  // the IDs occupied prevents a replacement from reusing a pathname while the
  // old generation is still being deleted.
  bool MarkRunsRetiring(const std::vector<uint32_t>& bucket_ids,
                        std::error_code& ec);

  // Remove a run's marker and free its ID (e.g. after compacting it away).
  // Deletes the marker file only; caller is responsible for deleting run files (.sst, .vpmeta, etc.).
  bool RemoveRun(uint32_t bucket_id, std::error_code& ec);

  // Bucket IDs in recency order (newest first).
  std::vector<std::string> GetRecencyOrder() const;

  // Seq range for a run (from its marker). Returns nullopt if no marker for that bucket_id.
  std::optional<std::pair<uint64_t, uint64_t>> GetRunSeqRange(uint32_t bucket_id) const;

  // Format bucket ID string from numeric id.
  static std::string BucketIdToString(uint32_t bucket_id);

  // Parse an ordinary or live/reserved detached ID. UINT32_MAX on failure.
  uint32_t ParseBucketId(const std::string& bucket_id) const;

private:
  struct RunInfo {
    uint32_t id;
    uint64_t min_seq;
    uint64_t max_seq;
    std::string marker_path;
    std::optional<uint64_t> generation_seq;
    std::optional<uint32_t> generation_slot;
    uint32_t generation_span = 1;
    uint32_t route_value = UINT32_MAX;
    bool complete = true;  // false only for an L0 run between AllocateForL0 and NotifyL0Complete
    uint64_t file_number = 0;
  };

  std::string data_directory_;
  uint32_t max_bucket_id_;
  std::vector<std::pair<uint32_t, uint32_t>> tier_ranges_;  // inclusive [lo, hi] per tier
  mutable std::mutex mutex_;

  std::vector<RunInfo> runs_;           // all live runs (have a marker)
  std::vector<uint32_t> free_set_;     // IDs that do not have a marker
  std::set<uint32_t> pending_ids_;     // IDs reserved by AllocateBucket(), not yet registered
  std::map<uint32_t, uint16_t> pending_generation_routes_; // one entry per replacement job
  bool expansion_pending_ = false;
  uint32_t expansion_logical_ = 0, expansion_lo_ = 0, expansion_hi_ = 0;
  void CancelTierExpansion(const TierExpansion&) noexcept;
  uint32_t CommitTierExpansion(const TierExpansion&) noexcept;

  bool removeOrphanMarkers(std::error_code& ec);
  std::string markerPath(uint32_t id, uint64_t min_seq, uint64_t max_seq,
                         uint64_t file_number) const;
  std::string l0GenerationPath(uint32_t id) const;
  int tierOfLocked(uint32_t bucket_id) const;
  std::string allocateFromRangeLocked(uint32_t lo, uint32_t hi, std::error_code& ec);
  uint32_t insertTierAtLocked(uint32_t logical_tier, uint32_t range_size);
};

}  // namespace axiom

#endif  // BUCKET_ID_ALLOCATOR_H
