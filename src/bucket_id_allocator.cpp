#include "bucket_id_allocator.h"
#include "storage_io.h"
#include "run_generation.h"
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <set>
#include <fcntl.h>
#include <unistd.h>

namespace axiom {

namespace {

const char kMarkerSuffix[] = ".marker";
const char kBucketPrefix[] = "bucket-";

bool parseMarkerFilename(const std::string& filename,
                         uint32_t& id, uint64_t& min_seq, uint64_t& max_seq) {
  if (filename.size() < sizeof(kBucketPrefix) + 2 ||
      filename.compare(0, sizeof(kBucketPrefix) - 1, kBucketPrefix) != 0)
    return false;
  if (filename.compare(filename.size() - sizeof(kMarkerSuffix) + 1,
                       sizeof(kMarkerSuffix) - 1, kMarkerSuffix) != 0)
    return false;
  // rest = "id-min-max" (no "bucket-" and no ".marker")
  size_t rest_len = filename.size() - (sizeof(kBucketPrefix) - 1) - (sizeof(kMarkerSuffix) - 1);
  if (rest_len == 0) return false;
  std::string rest = filename.substr(sizeof(kBucketPrefix) - 1, rest_len);
  size_t d1 = rest.find('-');
  size_t d2 = rest.rfind('-');
  if (d1 == std::string::npos || d2 == std::string::npos || d1 >= d2)
    return false;
  try {
    id = static_cast<uint32_t>(std::stoul(rest.substr(0, d1)));
    min_seq = std::stoull(rest.substr(d1 + 1, d2 - (d1 + 1)));
    max_seq = std::stoull(rest.substr(d2 + 1));
    return true;
  } catch (...) {
    return false;
  }
}

// Lock-free raw parse (no bound check): for use inside locked sections, where
// re-taking mutex_ would deadlock. UINT32_MAX on parse failure.
uint32_t ParseBucketNumberRaw(const std::string& bucket_id) {
  if (bucket_id.compare(0, sizeof(kBucketPrefix) - 1, kBucketPrefix) != 0)
    return UINT32_MAX;
  try {
    unsigned long v = std::stoul(bucket_id.substr(sizeof(kBucketPrefix) - 1));
    if (v >= UINT32_MAX) return UINT32_MAX;
    return static_cast<uint32_t>(v);
  } catch (...) {
    return UINT32_MAX;
  }
}

}  // namespace

BucketIdAllocator::BucketIdAllocator(const std::string& data_directory, uint32_t max_bucket_id,
                                     std::vector<std::pair<uint32_t, uint32_t>> tier_ranges)
    : data_directory_(data_directory),
      max_bucket_id_(max_bucket_id),
      tier_ranges_(std::move(tier_ranges)) {
  if (tier_ranges_.empty())
    tier_ranges_.push_back({0, max_bucket_id});
  for (uint32_t i = 0;; ++i) {
    free_set_.push_back(i);
    if (i == max_bucket_id) break;
  }
}

int BucketIdAllocator::tierOfLocked(uint32_t bucket_id) const {
  for (size_t t = 0; t < tier_ranges_.size(); ++t) {
    if (bucket_id >= tier_ranges_[t].first && bucket_id <= tier_ranges_[t].second)
      return static_cast<int>(t);
  }
  return -1;
}

int BucketIdAllocator::TierOfBucket(uint32_t bucket_id) const {
  std::lock_guard<std::mutex> lock(mutex_);  // tier_ranges_ grows via AddTier
  return tierOfLocked(bucket_id);
}

size_t BucketIdAllocator::NumTiers() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return tier_ranges_.size();
}

std::pair<uint32_t, uint32_t> BucketIdAllocator::TierRange(uint32_t tier) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (tier >= tier_ranges_.size()) return {0, 0};
  return tier_ranges_[tier];
}

uint32_t BucketIdAllocator::AddTier(uint32_t range_size) {
  std::lock_guard<std::mutex> lock(mutex_);
  return insertTierAtLocked(static_cast<uint32_t>(tier_ranges_.size()),
                            range_size);
}

uint32_t BucketIdAllocator::insertTierAtLocked(uint32_t logical_tier,
                                               uint32_t range_size) {
  if (logical_tier > tier_ranges_.size() || range_size == 0 ||
      max_bucket_id_ > UINT32_MAX - range_size)
    return UINT32_MAX;
  const uint32_t lo = max_bucket_id_ + 1;
  const uint32_t hi = lo + range_size - 1;
  tier_ranges_.insert(tier_ranges_.begin() +
                          static_cast<std::vector<std::pair<uint32_t, uint32_t>>::difference_type>(logical_tier),
                      {lo, hi});
  for (uint32_t id = lo;; ++id) {
    free_set_.push_back(id);
    if (id == hi) break;
  }
  max_bucket_id_ = hi;
  return logical_tier;
}

uint32_t BucketIdAllocator::InsertTierAt(uint32_t logical_tier,
                                         uint32_t range_size) {
  std::lock_guard<std::mutex> lock(mutex_);
  return insertTierAtLocked(logical_tier, range_size);
}

uint32_t BucketIdAllocator::InsertTierBeforeBottom(uint32_t range_size) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (tier_ranges_.empty()) return UINT32_MAX;
  return insertTierAtLocked(static_cast<uint32_t>(tier_ranges_.size() - 1),
                            range_size);
}

std::string BucketIdAllocator::allocateFromRangeLocked(uint32_t lo, uint32_t hi, std::error_code& ec) {
  for (size_t i = free_set_.size(); i-- > 0;) {
    uint32_t id = free_set_[i];
    if (id >= lo && id <= hi) {
      free_set_.erase(free_set_.begin() + static_cast<long>(i));
      return BucketIdToString(id);
    }
  }
  // ID-range exhaustion is a transient scheduling condition (IDs free as
  // merges retire runs), NOT storage failure. This used to fabricate
  // no_space_on_device — which sent a full day of diagnostics chasing a
  // "sick disk" through fstrim, volume resizes, fio replicas, and a drafted
  // provider ticket, while the actual condition was documented in a comment
  // at the retry site all along. Errors must never impersonate a different
  // subsystem's failure.
  ec = std::make_error_code(std::errc::resource_unavailable_try_again);
  return "";
}

bool BucketIdAllocator::Load(std::error_code& ec) {
  ec.clear();
  if ((ec = RecoverRunGenerations(data_directory_))) return false;
  std::lock_guard<std::mutex> lock(mutex_);
  runs_.clear();
  // The free set is rebuilt exactly once, from the marker scan below (every ID
  // without a marker). A pre-fill here would duplicate every free ID — a
  // duplicated ID gets allocated twice, and two live runs sharing an ID
  // overwrite each other's files (run files are named by ID alone).
  free_set_.clear();

  std::set<uint32_t> used_ids;
  std::error_code fec;
  if (!axiom::storage::fs::exists(data_directory_, fec)) {
    if (fec) ec = fec;
    for (uint32_t i = 0;; ++i) {
      free_set_.push_back(i);
      if (i == max_bucket_id_) break;
    }
    return true;  // empty dir is ok
  }
  for (const auto& entry : axiom::storage::fs::directory_iterator(data_directory_, fec)) {
    if (fec) { ec = fec; return false; }
    if (!entry.is_regular_file()) continue;
    std::string name = entry.path().filename().string();
    uint32_t id;
    uint64_t min_seq, max_seq;
    if (!parseMarkerFilename(name, id, min_seq, max_seq)) continue;
    if (id > max_bucket_id_) continue;
    RunInfo info;
    info.id = id;
    info.min_seq = min_seq;
    info.max_seq = max_seq;
    info.marker_path = entry.path().string();
    info.route_value = id;
    if (id <= UINT16_MAX) {
      std::optional<RunGeneration> generation;
      if ((ec = LoadRunGeneration(data_directory_, static_cast<uint16_t>(id), generation))) return false;
      if (generation) {
        if (generation->min_seq != min_seq || generation->max_seq != max_seq ||
            tierOfLocked(generation->route_value) != tierOfLocked(id)) {
          ec = std::make_error_code(std::errc::state_not_recoverable);
          return false;
        }
        info.route_value = generation->route_value;
      }
    }
    if (tierOfLocked(id) == 0) {
      axiom::storage::ifstream gen(l0GenerationPath(id));
      uint64_t generation_seq;
      uint32_t generation_slot;
      if (gen >> generation_seq >> generation_slot) {
        info.generation_seq = generation_seq;
        info.generation_slot = generation_slot;
        uint32_t generation_span = 1;
        if (gen >> generation_span && generation_span != 0)
          info.generation_span = generation_span;
      }
    }
    runs_.push_back(info);
    used_ids.insert(id);
  }

  for (uint32_t i = 0;; ++i) {
    if (used_ids.count(i) == 0)
      free_set_.push_back(i);
    if (i == max_bucket_id_) break;
  }

  return removeOrphanMarkers(ec);
}

bool BucketIdAllocator::CloseRecoveredL0Cohorts(
    uint32_t runs_per_generation, uint32_t max_generations,
    std::error_code& ec) {
  ec.clear();
  std::lock_guard<std::mutex> lock(mutex_);
  if (runs_per_generation == 0 || max_generations == 0 ||
      tier_ranges_.empty() || !pending_ids_.empty()) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return false;
  }
  const auto [lo, hi] = tier_ranges_[0];
  const uint64_t slots = runs_per_generation;
  const uint64_t range = slots * max_generations;
  if (range > static_cast<uint64_t>(hi) - lo + 1u) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return false;
  }

  // Startup only, before any producer or scheduler can observe these fields.
  // Keep the original durable identities untouched. This bounded pointer list
  // describes at most the existing L0 ID range, never a per-record population.
  std::vector<RunInfo*> recovered;
  for (RunInfo& run : runs_) {
    if (run.id < lo || run.id > hi) continue;
    if (!run.complete || !run.generation_seq || !run.generation_slot ||
        static_cast<uint64_t>(run.id) - lo >= range ||
        *run.generation_slot >= slots || run.generation_span == 0 ||
        run.generation_span > slots - *run.generation_slot ||
        *run.generation_seq > UINT64_MAX / slots - 1u ||
        *run.generation_seq % max_generations !=
            (static_cast<uint64_t>(run.id) - lo) / slots) {
      ec = std::make_error_code(std::errc::state_not_recoverable);
      return false;
    }
    recovered.push_back(&run);
  }
  std::sort(recovered.begin(), recovered.end(), [&](const RunInfo* a,
                                                   const RunInfo* b) {
    const uint64_t ap = (static_cast<uint64_t>(a->id) - lo) / slots;
    const uint64_t bp = (static_cast<uint64_t>(b->id) - lo) / slots;
    if (ap != bp) return ap < bp;
    return *a->generation_slot < *b->generation_slot;
  });

  // Validate every group before changing any scheduling identity. Never merge
  // two ages merely because their IDs share a routing level: intermediate
  // runs may contain newer versions, and disk records carry no per-key seq.
  for (size_t begin = 0; begin < recovered.size();) {
    const uint64_t physical =
        (static_cast<uint64_t>(recovered[begin]->id) - lo) / slots;
    const uint64_t generation = *recovered[begin]->generation_seq;
    uint64_t previous_end = 0;
    size_t end = begin;
    while (end < recovered.size() &&
           (static_cast<uint64_t>(recovered[end]->id) - lo) / slots ==
               physical) {
      const RunInfo& run = *recovered[end];
      if (*run.generation_seq != generation ||
          *run.generation_slot < previous_end) {
        ec = std::make_error_code(std::errc::state_not_recoverable);
        return false;
      }
      previous_end = *run.generation_slot + run.generation_span;
      ++end;
    }
    begin = end;
  }

  // No pre-crash MemtableSet can append another slot. Treat all surviving
  // inputs of each generation as a closed cohort: assign missing logical
  // positions to its existing neighbors, without adding a physical run,
  // changing recency, or claiming another generation's routing values.
  // .l0gen and marker files are deliberately NOT rewritten. Another crash
  // repeats this derivation from the authoritative surviving run identities.
  for (size_t begin = 0; begin < recovered.size();) {
    const uint64_t generation = *recovered[begin]->generation_seq;
    size_t end = begin + 1;
    while (end < recovered.size() &&
           *recovered[end]->generation_seq == generation) ++end;
    recovered[begin]->generation_slot = 0;
    for (size_t i = begin; i < end; ++i) {
      const uint32_t next = i + 1 < end
          ? *recovered[i + 1]->generation_slot : runs_per_generation;
      recovered[i]->generation_span = next - *recovered[i]->generation_slot;
    }
    begin = end;
  }
  return true;
}

bool BucketIdAllocator::removeOrphanMarkers(std::error_code& ec) {
  ec.clear();
  std::string vpmeta_prefix = data_directory_;
  if (!vpmeta_prefix.empty() && vpmeta_prefix.back() != '/')
    vpmeta_prefix += '/';
  std::vector<RunInfo> kept;
  for (const auto& r : runs_) {
    std::string vpmeta_path = vpmeta_prefix + BucketIdToString(r.id) + ".vpmeta";
    std::string runmeta_path = vpmeta_prefix + BucketIdToString(r.id) + ".rmeta";
    std::string manifest_path =
        vpmeta_prefix + BucketIdToString(r.id) + ".rmanifest";
    std::error_code fec;
    const bool have_vpmeta = axiom::storage::fs::exists(vpmeta_path, fec);
    if (fec) {
      ec = fec;
      return false;
    }
    const bool have_runmeta = axiom::storage::fs::exists(runmeta_path, fec);
    if (fec) {
      ec = fec;
      return false;
    }
    const bool have_manifest = axiom::storage::fs::exists(manifest_path, fec);
    if (fec) {
      ec = fec;
      return false;
    }
    if (have_vpmeta || have_runmeta || have_manifest) {
      kept.push_back(r);
    } else {
      // Missing every recovery metadata commit point durably invalidates an
      // output whose publication did not complete (or whose terminal rollback
      // was cut by a crash). Remove every artifact belonging to this exact bucket ID before
      // making the pathname reusable. Merely deleting the marker left stale
      // high-numbered SSTs behind; a later, smaller run reusing the ID would
      // discover those files as part of itself.
      const std::string bucket_prefix = BucketIdToString(r.id);
      std::vector<std::filesystem::path> artifacts;
      for (const auto& entry :
           axiom::storage::fs::directory_iterator(data_directory_, fec)) {
        if (fec) {
          ec = fec;
          return false;
        }
        if (!entry.is_regular_file()) continue;
        const std::string name = entry.path().filename().string();
        if (name.size() <= bucket_prefix.size() ||
            name.compare(0, bucket_prefix.size(), bucket_prefix) != 0)
          continue;
        const char delimiter = name[bucket_prefix.size()];
        if (delimiter == '-' || delimiter == '.')
          artifacts.push_back(entry.path());
      }
      if (fec) {
        ec = fec;
        return false;
      }
      for (const auto& path : artifacts) {
        axiom::storage::fs::remove(path, fec);
        if (fec) {
          ec = fec;
          return false;
        }
      }
      free_set_.push_back(r.id);
    }
  }
  runs_ = std::move(kept);
  return true;
}

std::string BucketIdAllocator::markerPath(uint32_t id, uint64_t min_seq, uint64_t max_seq) const {
  std::string p = data_directory_;
  if (!p.empty() && p.back() != '/') p += '/';
  p += "bucket-";
  p += std::to_string(id);
  p += "-";
  p += std::to_string(min_seq);
  p += "-";
  p += std::to_string(max_seq);
  p += kMarkerSuffix;
  return p;
}

std::string BucketIdAllocator::l0GenerationPath(uint32_t id) const {
  std::string p = data_directory_;
  if (!p.empty() && p.back() != '/') p += '/';
  return p + "bucket-" + std::to_string(id) + ".l0gen";
}

std::string BucketIdAllocator::AllocateForL0(
    uint64_t min_op_seq, uint64_t max_op_seq, uint64_t generation_seq,
    uint32_t generation_slot, uint32_t generation_span,
    uint32_t runs_per_generation,
    uint32_t max_generations, std::error_code& ec) {
  ec.clear();
  std::lock_guard<std::mutex> lock(mutex_);
  const auto [tier_lo, tier_hi] = tier_ranges_[0];
  const uint32_t runs = std::max<uint32_t>(1, runs_per_generation);
  const uint32_t generations = std::max<uint32_t>(1, max_generations);
  if (generation_span == 0 || generation_slot >= runs ||
      generation_span > runs - generation_slot ||
      static_cast<uint64_t>(runs) * generations >
          static_cast<uint64_t>(tier_hi) - tier_lo + 1) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return "";
  }
  const uint32_t physical_generation =
      static_cast<uint32_t>(generation_seq % generations);
  const uint32_t lo = tier_lo + physical_generation * runs;
  const uint32_t hi = lo + runs - 1;
  // A routing level belongs to one logical generation until ALL its old
  // physical runs retire, including incomplete/pending L0 publications.
  // A free individual ID is not permission to mix a newer cohort into a
  // partially retired one; its eventual whole-level route reset owns the
  // complete range. Same-generation flushes retain their existing parallelism.
  for (const RunInfo& live : runs_) {
    if (live.id >= lo && live.id <= hi &&
        (!live.generation_seq || *live.generation_seq != generation_seq)) {
      ec = std::make_error_code(std::errc::resource_unavailable_try_again);
      return "";
    }
  }
  std::string id_str = allocateFromRangeLocked(lo, hi, ec);
  if (id_str.empty())
    return "";
  uint32_t id = ParseBucketNumberRaw(id_str);
  std::string path = markerPath(id, min_op_seq, max_op_seq);
  axiom::storage::ofstream of(path);
  if (!of) {
    free_set_.push_back(id);
    ec = std::make_error_code(std::errc::io_error);
    return "";
  }
  axiom::storage::ofstream gen(l0GenerationPath(id), std::ios::trunc);
  if (!gen || !(gen << generation_seq << ' ' << generation_slot << ' '
                    << generation_span << '\n')) {
    of.close();
    std::error_code ignored;
    axiom::storage::fs::remove(path, ignored);
    free_set_.push_back(id);
    ec = std::make_error_code(std::errc::io_error);
    return "";
  }
  RunInfo info;
  info.id = id;
  info.min_seq = min_op_seq;
  info.max_seq = max_op_seq;
  info.marker_path = path;
  info.generation_seq = generation_seq;
  info.generation_slot = generation_slot;
  info.generation_span = generation_span;
  info.complete = false;
  runs_.push_back(info);
  return id_str;
}

void BucketIdAllocator::NotifyL0Complete(uint32_t bucket_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = std::find_if(runs_.begin(), runs_.end(),
                         [bucket_id](const RunInfo& r) { return r.id == bucket_id; });
  if (it != runs_.end())
    it->complete = true;
}

std::string BucketIdAllocator::AllocateBucket(std::error_code& ec) {
  ec.clear();
  std::lock_guard<std::mutex> lock(mutex_);
  std::string id_str = allocateFromRangeLocked(0, max_bucket_id_, ec);
  if (!id_str.empty())
    pending_ids_.insert(ParseBucketNumberRaw(id_str));
  return id_str;
}

std::string BucketIdAllocator::AllocateBucketInTier(uint32_t tier, std::error_code& ec,
                                                   uint32_t window) {
  ec.clear();
  std::lock_guard<std::mutex> lock(mutex_);
  if (tier >= tier_ranges_.size()) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return "";
  }
  auto [lo, hi] = tier_ranges_[tier];
  // ALLOCATION WINDOW: the caller may restrict allocation to the tier's low `window` ids.
  // Required for correctness, not just economy -- the TRLMap level's valueBits mirrors the
  // tier's CURRENT K_t, so while a tier is the deepest its 1-bit value field can name only
  // ids lo..lo+1. Handing out a third id would produce a route the field cannot encode.
  // The window only ever GROWS (a tier's K_t rises as the tree deepens and it becomes an
  // upper tier), so ids allocated under a narrow window stay encodable afterwards.
  if (window > 0 && static_cast<uint64_t>(lo) + window - 1 < hi)
    hi = lo + window - 1;
  // A canonical pathname may be free while its LOGICAL value is occupied by
  // another physical generation. Ordinary promotion must not allocate it.
  std::string id_str;
  for (size_t i = free_set_.size(); i-- > 0;) {
    const uint32_t id = free_set_[i];
    if (id < lo || id > hi || std::any_of(runs_.begin(), runs_.end(),
        [id](const RunInfo& run) { return run.route_value == id; })) continue;
    free_set_.erase(free_set_.begin() + static_cast<ptrdiff_t>(i));
    id_str = BucketIdToString(id);
    break;
  }
  if (id_str.empty()) ec = std::make_error_code(std::errc::resource_unavailable_try_again);
  if (!id_str.empty())
    pending_ids_.insert(ParseBucketNumberRaw(id_str));
  return id_str;
}

std::string BucketIdAllocator::AllocateRunGeneration(uint32_t tier,
    uint16_t route_value, std::error_code& ec) {
  ec.clear();
  std::lock_guard<std::mutex> lock(mutex_);
  if (tier >= tier_ranges_.size() || tierOfLocked(route_value) != static_cast<int>(tier) ||
      std::none_of(runs_.begin(), runs_.end(), [route_value](const RunInfo& run) {
          return (run.route_value == UINT32_MAX ? run.id : run.route_value) == route_value;
      })) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return {};
  }
  const auto [lo, hi] = tier_ranges_[tier];
  std::string id;
  for (size_t i = free_set_.size(); i-- > 0;) {
    const uint32_t physical = free_set_[i];
    if (physical < lo || physical > hi ||
        (physical != route_value && std::any_of(runs_.begin(), runs_.end(),
            [physical](const RunInfo& run) { return run.route_value == physical; }))) continue;
    free_set_.erase(free_set_.begin() + static_cast<ptrdiff_t>(i));
    id = BucketIdToString(physical);
    break;
  }
  if (id.empty()) ec = std::make_error_code(std::errc::resource_unavailable_try_again);
  if (!id.empty()) pending_ids_.insert(ParseBucketNumberRaw(id));
  return id;
}

uint32_t BucketIdAllocator::RouteValue(uint32_t physical) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto found = std::find_if(runs_.begin(), runs_.end(),
      [physical](const RunInfo& run) { return run.id == physical; });
  return found == runs_.end() || found->route_value == UINT32_MAX ? physical : found->route_value;
}

std::vector<BucketIdAllocator::TierRun> BucketIdAllocator::GetCompleteRunsInTier(uint32_t tier) const {
  std::vector<TierRun> out;
  std::lock_guard<std::mutex> lock(mutex_);
  if (tier >= tier_ranges_.size())
    return out;
  const auto [lo, hi] = tier_ranges_[tier];
  for (const auto& r : runs_) {
    if (r.complete && r.id >= lo && r.id <= hi)
      out.push_back(TierRun{r.id, r.min_seq, r.max_seq,
                            r.generation_seq, r.generation_slot,
                            r.generation_span,
                            r.route_value == UINT32_MAX ? r.id : r.route_value});
  }
  std::sort(out.begin(), out.end(), [tier](const TierRun& a, const TierRun& b) {
    if (tier == 0 && a.generation_seq && b.generation_seq) {
      if (*a.generation_seq != *b.generation_seq)
        return *a.generation_seq < *b.generation_seq;
      if (a.generation_slot && b.generation_slot &&
          *a.generation_slot != *b.generation_slot)
        return *a.generation_slot < *b.generation_slot;
    }
    return a.max_seq < b.max_seq;  // oldest first
  });
  return out;
}

size_t BucketIdAllocator::GetPhysicalRunCountInTier(uint32_t tier) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (tier >= tier_ranges_.size()) return 0;
  const auto [lo, hi] = tier_ranges_[tier];
  return static_cast<size_t>(std::count_if(
      runs_.begin(), runs_.end(), [lo, hi](const RunInfo& r) {
        return r.id >= lo && r.id <= hi;
      }));
}

size_t BucketIdAllocator::GetLogicalRunCountInTier(uint32_t tier) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (tier >= tier_ranges_.size()) return 0;
  const auto [lo, hi] = tier_ranges_[tier];
  size_t count = 0;
  for (const RunInfo& run : runs_) {
    if (run.id < lo || run.id > hi) continue;
    count += tier == 0 ? std::max<uint32_t>(1, run.generation_span) : 1;
  }
  return count;
}

uint64_t BucketIdAllocator::NextL0SetOrdinal(uint32_t slots_per_generation) const {
  const uint64_t slots = std::max<uint32_t>(1, slots_per_generation);
  uint64_t next = 0;
  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto& r : runs_) {
    if (!r.generation_seq || !r.generation_slot || *r.generation_slot >= slots)
      continue;
    if (*r.generation_seq > (UINT64_MAX - *r.generation_slot) / slots)
      continue;
    const uint64_t span = std::max<uint32_t>(1, r.generation_span);
    const uint64_t base = *r.generation_seq * slots + *r.generation_slot;
    next = std::max(next, base + std::min<uint64_t>(span, slots - *r.generation_slot));
  }
  return next;
}

void BucketIdAllocator::ReleaseBucket(uint32_t bucket_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = pending_ids_.find(bucket_id);
  if (it != pending_ids_.end()) {
    pending_ids_.erase(it);
    free_set_.push_back(bucket_id);
  }
}

bool BucketIdAllocator::RegisterCompactedRun(uint32_t bucket_id, uint64_t min_seq,
                                             uint64_t max_seq, std::error_code& ec,
                                             bool complete, std::optional<uint16_t> route_value) {
  ec.clear();
  if (bucket_id > max_bucket_id_) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (route_value) {
    std::optional<RunGeneration> generation;
    if (bucket_id > UINT16_MAX || tierOfLocked(bucket_id) < 0 ||
        tierOfLocked(bucket_id) != tierOfLocked(*route_value)) {
      ec = std::make_error_code(std::errc::invalid_argument);
      return false;
    }
    if ((ec = LoadRunGeneration(data_directory_, static_cast<uint16_t>(bucket_id), generation)))
      return false;
    if (!generation || generation->route_value != *route_value ||
        generation->min_seq != min_seq || generation->max_seq != max_seq) {
      ec = std::make_error_code(std::errc::state_not_recoverable);
      return false;
    }
  }
  bool already_in_runs = std::find_if(runs_.begin(), runs_.end(), [bucket_id](const RunInfo& r) { return r.id == bucket_id; }) != runs_.end();
  if (already_in_runs) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return false;
  }
  auto pending_it = pending_ids_.find(bucket_id);
  if (pending_it != pending_ids_.end()) {
    pending_ids_.erase(pending_it);
  } else {
    auto it = std::find(free_set_.begin(), free_set_.end(), bucket_id);
    if (it == free_set_.end()) {
      ec = std::make_error_code(std::errc::invalid_argument);  // id not free and not reserved
      return false;
    }
    free_set_.erase(it);
  }
  std::string path = markerPath(bucket_id, min_seq, max_seq);
  const std::string tmp = path + ".tmp";
  int marker_fd = axiom::storage::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  bool marker_ok = marker_fd >= 0;
  int marker_errno = marker_ok ? 0 : errno;
  if (marker_ok && axiom::storage::fsync(marker_fd) != 0) {
    marker_ok = false;
    marker_errno = errno;
  }
  if (marker_fd >= 0 && axiom::storage::close(marker_fd) != 0 && marker_ok) {
    marker_ok = false;
    marker_errno = errno;
  }
  std::error_code marker_ec;
  if (marker_ok) axiom::storage::fs::rename(tmp, path, marker_ec);
  if (marker_ec) {
    marker_ok = false;
    marker_errno = marker_ec.value();
  }
  if (marker_ok) {
    int dfd = axiom::storage::open(data_directory_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0 || axiom::storage::fsync(dfd) != 0) {
      marker_ok = false;
      marker_errno = errno ? errno : EIO;
    }
    if (dfd >= 0) axiom::storage::close(dfd);
  }
  if (!marker_ok) {
    std::error_code ignored;
    axiom::storage::fs::remove(tmp, ignored);
    // If rename succeeded but the directory fsync failed, retain the marker:
    // the caller will retry and Load can recover either durable outcome. The
    // in-memory allocator must still regard the reserved ID as pending until
    // a retry observes/reconciles it.
    if (axiom::storage::fs::exists(path, ignored))
      axiom::storage::fs::remove(path, ignored);
    // Environmental refusal: the caller blocks and retries. The id goes back
    // to PENDING, not the free set — a freed id is allocatable, and a
    // concurrent flush could steal it between retry attempts, after which
    // the retry would register a run over someone else's bucket number.
    pending_ids_.insert(bucket_id);
    ec = std::error_code(marker_errno ? marker_errno : EIO,
                         std::system_category());
    return false;
  }
  RunInfo info;
  info.id = bucket_id;
  info.min_seq = min_seq;
  info.max_seq = max_seq;
  info.marker_path = path;
  info.complete = complete;
  info.route_value = route_value ? static_cast<uint32_t>(*route_value) : bucket_id;
  runs_.push_back(info);
  return true;
}

void BucketIdAllocator::NotifyCompactedRunComplete(uint32_t bucket_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = std::find_if(runs_.begin(), runs_.end(),
                         [bucket_id](const RunInfo& r) { return r.id == bucket_id; });
  if (it != runs_.end()) it->complete = true;
}

bool BucketIdAllocator::MarkRunsRetiring(
    const std::vector<uint32_t>& bucket_ids, std::error_code& ec) {
  ec.clear();
  std::lock_guard<std::mutex> lock(mutex_);

  // Validate the whole set before mutating any member. A partially withdrawn
  // merge input set is not a state the scheduler can reason about.
  std::vector<RunInfo*> found;
  found.reserve(bucket_ids.size());
  for (uint32_t id : bucket_ids) {
    auto it = std::find_if(runs_.begin(), runs_.end(),
                           [id](const RunInfo& r) { return r.id == id; });
    if (it == runs_.end() || !it->complete) {
      ec = std::make_error_code(std::errc::state_not_recoverable);
      return false;
    }
    found.push_back(&*it);
  }
  for (RunInfo* run : found) run->complete = false;
  return true;
}

bool BucketIdAllocator::RemoveRun(uint32_t bucket_id, std::error_code& ec) {
  ec.clear();
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = std::find_if(runs_.begin(), runs_.end(), [bucket_id](const RunInfo& r) { return r.id == bucket_id; });
  if (it == runs_.end()) {
    return true;  // already removed
  }
  // An ID must not become reusable until its durable identity has actually
  // disappeared.  The old ordering erased the in-memory run and appended its
  // ID to free_set_ even when unlinking the marker failed; a subsequent
  // allocation could then overwrite a still-published run.  Keep the ID
  // occupied on every filesystem error.  A marker may already have been
  // removed if the l0-generation unlink fails, but that is still safer than
  // pathname reuse and the caller treats the failure as fatal/recoverable.
  std::string path = it->marker_path;
  std::error_code fec;
  axiom::storage::fs::remove(path, fec);
  if (fec) {
    ec = fec;
    return false;
  }
  std::error_code gen_ec;
  axiom::storage::fs::remove(l0GenerationPath(bucket_id), gen_ec);
  if (gen_ec) {
    ec = gen_ec;
    return false;
  }
  axiom::storage::fs::remove(data_directory_ + "/" + BucketIdToString(bucket_id) + ".rbind", gen_ec);
  if (gen_ec) { ec = gen_ec; return false; }
  runs_.erase(it);
  free_set_.push_back(bucket_id);
  return true;
}

std::vector<std::string> BucketIdAllocator::GetRecencyOrder() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<RunInfo> copy = runs_;
  std::sort(copy.begin(), copy.end(), [](const RunInfo& a, const RunInfo& b) {
    return a.max_seq > b.max_seq;  // newest first
  });
  std::vector<std::string> out;
  out.reserve(copy.size());
  for (const auto& r : copy)
    out.push_back(BucketIdToString(r.id));
  return out;
}

std::optional<std::pair<uint64_t, uint64_t>> BucketIdAllocator::GetRunSeqRange(uint32_t bucket_id) const {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = std::find_if(runs_.begin(), runs_.end(), [bucket_id](const RunInfo& r) { return r.id == bucket_id; });
  if (it == runs_.end()) return std::nullopt;
  return std::make_pair(it->min_seq, it->max_seq);
}

std::string BucketIdAllocator::BucketIdToString(uint32_t bucket_id) {
  return std::string("bucket-") + std::to_string(bucket_id);
}

uint32_t BucketIdAllocator::ParseBucketId(const std::string& bucket_id) const {
  std::lock_guard<std::mutex> lock(mutex_);  // max_bucket_id_ grows via AddTier
  uint32_t v = ParseBucketNumberRaw(bucket_id);
  if (v > max_bucket_id_) return max_bucket_id_ + 1;
  return v;
}

}  // namespace axiom
