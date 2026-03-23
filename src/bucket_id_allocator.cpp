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

}  // namespace

BucketIdAllocator::BucketIdAllocator(const std::string& data_directory, uint32_t max_bucket_id)
    : data_directory_(data_directory),
      max_bucket_id_(max_bucket_id),
      next_seq_(0) {
  for (uint32_t i = 0; i <= max_bucket_id; ++i)
    free_set_.push_back(i);
}

bool BucketIdAllocator::Load(std::error_code& ec) {
  ec.clear();
  std::lock_guard<std::mutex> lock(mutex_);
  runs_.clear();
  free_set_.clear();
  for (uint32_t i = 0; i <= max_bucket_id_; ++i)
    free_set_.push_back(i);

  std::set<uint32_t> used_ids;
  std::error_code fec;
  if (!std::filesystem::exists(data_directory_, fec)) {
    if (fec) ec = fec;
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
  if (free_set_.empty()) {
    ec = std::make_error_code(std::errc::no_space_on_device);
    return {"", 0};
  }
  uint32_t id = free_set_.back();
  free_set_.pop_back();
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
  runs_.push_back(info);
  return {BucketIdToString(id), seq};
}

void BucketIdAllocator::NotifyL0Complete() {
  std::lock_guard<std::mutex> lock(mutex_);
  next_seq_++;
}

std::string BucketIdAllocator::AllocateBucket(std::error_code& ec) {
  ec.clear();
  std::lock_guard<std::mutex> lock(mutex_);
  if (free_set_.empty()) {
    ec = std::make_error_code(std::errc::no_space_on_device);
    return "";
  }
  uint32_t id = free_set_.back();
  free_set_.pop_back();
  pending_ids_.insert(id);
  return BucketIdToString(id);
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
  if (bucket_id.compare(0, sizeof(kBucketPrefix) - 1, kBucketPrefix) != 0)
    return max_bucket_id_ + 1;
  try {
    unsigned long v = std::stoul(bucket_id.substr(sizeof(kBucketPrefix) - 1));
    if (v > max_bucket_id_) return max_bucket_id_ + 1;
    return static_cast<uint32_t>(v);
  } catch (...) {
    return max_bucket_id_ + 1;
  }
}

}  // namespace axiom
