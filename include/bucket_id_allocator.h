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
class BucketIdAllocator {
public:
  // data_directory: where marker files live (e.g. same as DB data dir).
  // max_bucket_id: inclusive upper bound; valid IDs are 0..max_bucket_id (e.g. (1<<valueBits)-1).
  BucketIdAllocator(const std::string& data_directory, uint32_t max_bucket_id);

  // Scan data_directory for *.marker files, build recency and free set.
  // Removes orphan markers (marker exists but no .vpmeta for that bucket).
  // Returns false on error (ec set).
  bool Load(std::error_code& ec);

  // Allocate a bucket ID and seq for a new L0 run. Creates marker bucket-<id>-<seq>-<seq>.marker.
  // Does NOT increment next_seq; caller must call NotifyL0Complete() when the L0 run finishes.
  // Returns (bucket_id string e.g. "bucket-5", seq). On failure returns ("", 0) and sets ec.
  std::pair<std::string, uint64_t> AllocateForL0(std::error_code& ec);

  // Call when an L0 run has completed (so next_seq can advance).
  void NotifyL0Complete();

  // Reserve a bucket ID for a new run (e.g. compaction output). Does not create a marker.
  // Caller must call RegisterCompactedRun(id, min_seq, max_seq) after the run is written.
  // Returns bucket ID string (e.g. "bucket-5") or empty string and sets ec on failure.
  std::string AllocateBucket(std::error_code& ec);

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
  };

  std::string data_directory_;
  uint32_t max_bucket_id_;
  mutable std::mutex mutex_;

  std::vector<RunInfo> runs_;           // all live runs (have a marker)
  std::vector<uint32_t> free_set_;     // IDs that do not have a marker
  std::set<uint32_t> pending_ids_;     // IDs reserved by AllocateBucket(), not yet registered
  uint64_t next_seq_;                  // next sequence number to assign for L0

  bool removeOrphanMarkers(std::error_code& ec);
  std::string markerPath(uint32_t id, uint64_t min_seq, uint64_t max_seq) const;
};

}  // namespace axiom

#endif  // BUCKET_ID_ALLOCATOR_H
