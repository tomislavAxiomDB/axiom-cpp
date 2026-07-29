#include "bucket_id_allocator.h"
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <set>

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
      tier_ranges_(std::move(tier_ranges)),
      next_seq_(0) {
  if (tier_ranges_.empty())
    tier_ranges_.push_back({0, max_bucket_id});
  tier_half_.assign(tier_ranges_.size(), 0);
  for (uint32_t i = 0; i <= max_bucket_id; ++i)
    free_set_.push_back(i);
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
  const uint32_t lo = max_bucket_id_ + 1;
  const uint32_t hi = lo + range_size - 1;
  tier_ranges_.push_back({lo, hi});
  tier_half_.push_back(0);
  for (uint32_t id = lo; id <= hi; ++id)
    free_set_.push_back(id);
  max_bucket_id_ = hi;
  return static_cast<uint32_t>(tier_ranges_.size() - 1);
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
  std::lock_guard<std::mutex> lock(mutex_);
  runs_.clear();
  // The free set is rebuilt exactly once, from the marker scan below (every ID
  // without a marker). A pre-fill here would duplicate every free ID — a
  // duplicated ID gets allocated twice, and two live runs sharing an ID
  // overwrite each other's files (run files are named by ID alone).
  free_set_.clear();

  std::set<uint32_t> used_ids;
  std::error_code fec;
  if (!std::filesystem::exists(data_directory_, fec)) {
    if (fec) ec = fec;
    for (uint32_t i = 0; i <= max_bucket_id_; ++i)
      free_set_.push_back(i);
    return true;  // empty dir is ok
  }
  for (const auto& entry : std::filesystem::directory_iterator(data_directory_, fec)) {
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
    runs_.push_back(info);
    used_ids.insert(id);
  }

  for (uint32_t i = 0; i <= max_bucket_id_; ++i) {
    if (used_ids.count(i) == 0)
      free_set_.push_back(i);
  }

  next_seq_ = 0;
  for (const auto& r : runs_) {
    if (r.max_seq >= next_seq_)
      next_seq_ = r.max_seq + 1;
  }

  // Arch v2 4e: re-derive each tier's ACCEPTING generation half. New runs
  // were landing in the half of the newest marker; a crash mid-merge leaves
  // both halves populated, and choosing the newest-marker half means the
  // retired inputs sit in the other half, exactly where the re-run merge
  // will look for them. (The TRLMap itself restarts cold, so this is
  // allocation-placement sanity, not index correctness.)
  tier_half_.assign(tier_ranges_.size(), 0);
  for (size_t t = 0; t < tier_ranges_.size(); ++t) {
    uint64_t newest = 0;
    bool any = false;
    const auto [lo, hi] = tier_ranges_[t];
    const uint32_t half_size = (hi - lo + 1) / 2;
    if (half_size == 0) continue;
    for (const auto& r : runs_) {
      if (r.id < lo || r.id > hi) continue;
      if (!any || r.max_seq >= newest) {
        newest = r.max_seq;
        tier_half_[t] = (r.id >= lo + half_size) ? 1 : 0;
        any = true;
      }
    }
  }

  return removeOrphanMarkers(ec);
}

bool BucketIdAllocator::removeOrphanMarkers(std::error_code& ec) {
  (void)ec;
  std::string vpmeta_prefix = data_directory_;
  if (!vpmeta_prefix.empty() && vpmeta_prefix.back() != '/')
    vpmeta_prefix += '/';
  std::vector<RunInfo> kept;
  for (const auto& r : runs_) {
    std::string vpmeta_path = vpmeta_prefix + BucketIdToString(r.id) + ".vpmeta";
    std::error_code fec;
    if (std::filesystem::exists(vpmeta_path, fec)) {
      kept.push_back(r);
    } else {
      std::filesystem::remove(r.marker_path, fec);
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

std::pair<std::string, uint64_t> BucketIdAllocator::AllocateForL0(std::error_code& ec) {
  ec.clear();
  std::lock_guard<std::mutex> lock(mutex_);
  const auto [lo, hi] =
      halfRangeLocked(0, tier_half_.empty() ? 0 : tier_half_[0]);
  std::string id_str = allocateFromRangeLocked(lo, hi, ec);
  if (id_str.empty())
    return {"", 0};
  uint32_t id = ParseBucketNumberRaw(id_str);
  uint64_t seq = next_seq_;
  std::string path = markerPath(id, seq, seq);
  std::ofstream of(path);
  if (!of) {
    free_set_.push_back(id);
    ec = std::make_error_code(std::errc::io_error);
    return {"", 0};
  }
  RunInfo info;
  info.id = id;
  info.min_seq = seq;
  info.max_seq = seq;
  info.marker_path = path;
  info.complete = false;
  runs_.push_back(info);
  return {id_str, seq};
}

void BucketIdAllocator::NotifyL0Complete(uint32_t bucket_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = std::find_if(runs_.begin(), runs_.end(),
                         [bucket_id](const RunInfo& r) { return r.id == bucket_id; });
  if (it != runs_.end())
    it->complete = true;
  next_seq_++;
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
  auto [lo, hi] = halfRangeLocked(
      tier, tier < tier_half_.size() ? tier_half_[tier] : 0);
  // ALLOCATION WINDOW: the caller may restrict allocation to the half's low `window` ids.
  // Required for correctness, not just economy -- the TRLMap level's valueBits mirrors the
  // tier's CURRENT K_t, so while a tier is the deepest its 1-bit value field can name only
  // ids lo..lo+1. Handing out a third id would produce a route the field cannot encode.
  // The window only ever GROWS (a tier's K_t rises as the tree deepens and it becomes an
  // upper tier), so ids allocated under a narrow window stay encodable afterwards.
  if (window > 0 && static_cast<uint64_t>(lo) + window - 1 < hi)
    hi = lo + window - 1;
  std::string id_str = allocateFromRangeLocked(lo, hi, ec);
  if (!id_str.empty())
    pending_ids_.insert(ParseBucketNumberRaw(id_str));
  return id_str;
}

std::pair<uint32_t, uint32_t> BucketIdAllocator::halfRangeLocked(uint32_t tier, uint8_t half) const {
  // Tier ranges are constructed with even width (2 generation halves of
  // k_general ids each -- arch v2 4e). Half 0 = low ids, half 1 = high.
  const auto [lo, hi] = tier_ranges_[tier];
  const uint32_t half_size = (hi - lo + 1) / 2;
  if (half_size == 0) return {lo, hi};   // degenerate 1-id range (tests)
  const uint32_t hlo = lo + (half ? half_size : 0);
  return {hlo, hlo + half_size - 1};
}

uint8_t BucketIdAllocator::FlipTierHalf(uint32_t tier) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (tier >= tier_half_.size()) tier_half_.resize(tier + 1, 0);
  const uint8_t old = tier_half_[tier];
  tier_half_[tier] = static_cast<uint8_t>(old ^ 1u);
  return old;
}

bool BucketIdAllocator::FlipTierHalfIfQuiescent(uint32_t tier, uint8_t* old_half) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (tier >= tier_ranges_.size()) return false;
  if (tier >= tier_half_.size()) tier_half_.resize(tier + 1, 0);
  const uint8_t cur = tier_half_[tier];
  const auto [lo, hi] = halfRangeLocked(tier, cur);
  for (const auto& r : runs_) {
    if (r.id >= lo && r.id <= hi && !r.complete) return false;
  }
  tier_half_[tier] = static_cast<uint8_t>(cur ^ 1u);
  *old_half = cur;
  return true;
}

uint8_t BucketIdAllocator::TierHalf(uint32_t tier) const {
  std::lock_guard<std::mutex> lock(mutex_);
  return tier < tier_half_.size() ? tier_half_[tier] : 0;
}

uint8_t BucketIdAllocator::HalfOfBucket(uint32_t bucket_id) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const int t = tierOfLocked(bucket_id);
  if (t < 0) return 0;
  const auto [lo, hi] = tier_ranges_[static_cast<size_t>(t)];
  const uint32_t half_size = (hi - lo + 1) / 2;
  return (half_size > 0 && bucket_id >= lo + half_size) ? 1 : 0;
}

std::vector<BucketIdAllocator::TierRun> BucketIdAllocator::GetCompleteRunsInTierHalf(
    uint32_t tier, uint8_t half) const {
  std::vector<TierRun> out;
  std::lock_guard<std::mutex> lock(mutex_);
  if (tier >= tier_ranges_.size()) return out;
  const auto [lo, hi] = halfRangeLocked(tier, half);
  for (const auto& r : runs_) {
    if (r.complete && r.id >= lo && r.id <= hi)
      out.push_back(TierRun{r.id, r.min_seq, r.max_seq});
  }
  std::sort(out.begin(), out.end(), [](const TierRun& a, const TierRun& b) {
    return a.max_seq < b.max_seq;
  });
  return out;
}

std::vector<BucketIdAllocator::TierRun> BucketIdAllocator::GetCompleteRunsInTier(uint32_t tier) const {
  std::vector<TierRun> out;
  std::lock_guard<std::mutex> lock(mutex_);
  if (tier >= tier_ranges_.size())
    return out;
  const auto [lo, hi] = halfRangeLocked(
      tier, tier < tier_half_.size() ? tier_half_[tier] : 0);
  for (const auto& r : runs_) {
    if (r.complete && r.id >= lo && r.id <= hi)
      out.push_back(TierRun{r.id, r.min_seq, r.max_seq});
  }
  std::sort(out.begin(), out.end(), [](const TierRun& a, const TierRun& b) {
    return a.max_seq < b.max_seq;  // oldest first
  });
  return out;
}

void BucketIdAllocator::ReleaseBucket(uint32_t bucket_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = pending_ids_.find(bucket_id);
  if (it != pending_ids_.end()) {
    pending_ids_.erase(it);
    free_set_.push_back(bucket_id);
  }
}

bool BucketIdAllocator::RegisterCompactedRun(uint32_t bucket_id, uint64_t min_seq, uint64_t max_seq, std::error_code& ec) {
  ec.clear();
  if (bucket_id > max_bucket_id_) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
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
  std::ofstream of(path);
  if (!of) {
    free_set_.push_back(bucket_id);
    ec = std::make_error_code(std::errc::io_error);
    return false;
  }
  RunInfo info;
  info.id = bucket_id;
  info.min_seq = min_seq;
  info.max_seq = max_seq;
  info.marker_path = path;
  runs_.push_back(info);
  return true;
}

bool BucketIdAllocator::RemoveRun(uint32_t bucket_id, std::error_code& ec) {
  ec.clear();
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = std::find_if(runs_.begin(), runs_.end(), [bucket_id](const RunInfo& r) { return r.id == bucket_id; });
  if (it == runs_.end()) {
    return true;  // already removed
  }
  std::string path = it->marker_path;
  runs_.erase(it);
  std::error_code fec;
  std::filesystem::remove(path, fec);
  if (fec) ec = fec;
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
