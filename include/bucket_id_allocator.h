#ifndef BUCKET_ID_ALLOCATOR_H
#define BUCKET_ID_ALLOCATOR_H

#include <cstdint>
#include <string>
#include <vector>
#include <set>
#include <system_error>
#include <mutex>
#include <optional>

namespace axiom {

// Allocates bucket IDs from a bounded pool [0, max_bucket_id] and persists recency
// via marker files: bucket-<id>-<min_seq>-<max_seq>.marker (filename only; no content).
// Recency = newest first = sort by max_seq descending.
//
// Tiers (size-tiered compaction): the ID space may be partitioned into contiguous
// per-tier ranges. A run's tier membership is implicit in its bucket ID. L0 runs
// draw from tier 0; compaction outputs draw from an explicit tier.
class BucketIdAllocator {
public:
  // A live run described for tier scheduling.
  struct TierRun {
    uint32_t id;
    uint64_t min_seq;
    uint64_t max_seq;
  };

  // data_directory: where marker files live (e.g. same as DB data dir).
  // max_bucket_id: inclusive upper bound; valid IDs are 0..max_bucket_id (e.g. (1<<valueBits)-1).
  // tier_ranges: inclusive [lo, hi] ID range per tier, ascending and non-overlapping,
  // within [0, max_bucket_id]. Empty means one tier covering the whole space.
  BucketIdAllocator(const std::string& data_directory, uint32_t max_bucket_id,
                    std::vector<std::pair<uint32_t, uint32_t>> tier_ranges = {});

  // Scan data_directory for *.marker files, build recency and free set.
  // Removes orphan markers (marker exists but no .vpmeta for that bucket).
  // Returns false on error (ec set).
  bool Load(std::error_code& ec);

  // Allocate a bucket ID and seq for a new L0 run (from tier 0's range). Creates marker
  // bucket-<id>-<seq>-<seq>.marker.
  // Does NOT increment next_seq; caller must call NotifyL0Complete(id) when the L0 run finishes.
  // Returns (bucket_id string e.g. "bucket-5", seq). On failure returns ("", 0) and sets ec.
  std::pair<std::string, uint64_t> AllocateForL0(std::error_code& ec);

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

  // Tier index owning this bucket ID, or -1 if the ID is out of every tier's range.
  int TierOfBucket(uint32_t bucket_id) const;

  // Number of configured tiers (>= 1; 1 when no explicit ranges were given).
  size_t NumTiers() const;

  // Append a new tier owning the next range_size IDs past the current maximum
  // (size-tiered growth: tiers materialize as merges promote past the deepest
  // level). Returns the new tier's index. The caller must make the matching
  // TRLMap level routable BEFORE allocating from this tier.
  uint32_t AddTier(uint32_t range_size);

  // Inclusive [lo, hi] bucket-ID range owned by a tier.
  std::pair<uint32_t, uint32_t> TierRange(uint32_t tier) const;

  // Complete runs whose IDs fall in the given tier's ACCEPTING half, oldest
  // first (max_seq ascending). Runs still being written are excluded.
  // (Arch v2 4e: each tier's id range holds two generation halves; new runs
  // land in the accepting half, a merge consumes the other one wholesale.)
  std::vector<TierRun> GetCompleteRunsInTier(uint32_t tier) const;

  // Complete runs in a SPECIFIC half of the tier's range (0 or 1) -- merge
  // input selection reads the retired half after FlipTierHalf.
  std::vector<TierRun> GetCompleteRunsInTierHalf(uint32_t tier, uint8_t half) const;

  // Flip the tier's accepting half; returns the OLD half (the one a merge is
  // about to consume). New allocations land in the new half immediately.
  uint8_t FlipTierHalf(uint32_t tier);

  // Flip ONLY if every run in the accepting half is complete (atomic with
  // allocation, so nothing can land in the old half after the flip). A merge
  // must consume the WHOLE half -- a mid-flight L0 run left behind would have
  // its routes reset with nothing merged. Returns false (no flip) if an
  // incomplete run exists; the caller retries on a later scheduler pass.
  bool FlipTierHalfIfQuiescent(uint32_t tier, uint8_t* old_half);

  // Accepting half of a tier / half owning a bucket id.
  uint8_t TierHalf(uint32_t tier) const;
  uint8_t HalfOfBucket(uint32_t bucket_id) const;

  // Release a reserved bucket ID (e.g. compaction failed after AllocateBucket). Puts ID back in free set.
  void ReleaseBucket(uint32_t bucket_id);

  // Register a compacted run: create marker bucket-<id>-<min_seq>-<max_seq>.marker.
  // bucket_id must be free or reserved via AllocateBucket().
  // Returns false on error (ec set).
  bool RegisterCompactedRun(uint32_t bucket_id, uint64_t min_seq, uint64_t max_seq, std::error_code& ec);

  // Remove a run's marker and free its ID (e.g. after compacting it away).
  // Deletes the marker file only; caller is responsible for deleting run files (.sst, .vpmeta, etc.).
  bool RemoveRun(uint32_t bucket_id, std::error_code& ec);

  // Bucket IDs in recency order (newest first).
  std::vector<std::string> GetRecencyOrder() const;

  // Seq range for a run (from its marker). Returns nullopt if no marker for that bucket_id.
  std::optional<std::pair<uint64_t, uint64_t>> GetRunSeqRange(uint32_t bucket_id) const;

  // Format bucket ID string from numeric id.
  static std::string BucketIdToString(uint32_t bucket_id);

  // Parse numeric id from bucket_id string (e.g. "bucket-5" -> 5). Returns max_bucket_id+1 on parse failure.
  uint32_t ParseBucketId(const std::string& bucket_id) const;

private:
  struct RunInfo {
    uint32_t id;
    uint64_t min_seq;
    uint64_t max_seq;
    std::string marker_path;
    bool complete = true;  // false only for an L0 run between AllocateForL0 and NotifyL0Complete
  };

  std::string data_directory_;
  uint32_t max_bucket_id_;
  std::vector<std::pair<uint32_t, uint32_t>> tier_ranges_;  // inclusive [lo, hi] per tier
  std::vector<uint8_t> tier_half_;  // accepting generation half per tier (4e)
  mutable std::mutex mutex_;

  std::vector<RunInfo> runs_;           // all live runs (have a marker)
  std::vector<uint32_t> free_set_;     // IDs that do not have a marker
  std::set<uint32_t> pending_ids_;     // IDs reserved by AllocateBucket(), not yet registered
  uint64_t next_seq_;                  // next sequence number to assign for L0

  bool removeOrphanMarkers(std::error_code& ec);
  std::string markerPath(uint32_t id, uint64_t min_seq, uint64_t max_seq) const;
  int tierOfLocked(uint32_t bucket_id) const;
  std::string allocateFromRangeLocked(uint32_t lo, uint32_t hi, std::error_code& ec);
  // [lo, hi] of one generation half of a tier's (even-width) range.
  std::pair<uint32_t, uint32_t> halfRangeLocked(uint32_t tier, uint8_t half) const;
};

}  // namespace axiom

#endif  // BUCKET_ID_ALLOCATOR_H
