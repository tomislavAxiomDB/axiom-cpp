#include "bftree_db.h"
#include "bftree_ffi.h"
#include "core/db_factory.h"
#include "utils/utils.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <limits>
#include <mutex>
#include <system_error>
#include <sys/stat.h>
#include <tuple>
#include <unistd.h>

namespace ycsbc {
namespace {
void Require(bool value, const char* message) {
  if (!value) throw utils::Exception(std::string("[bftree] ") + message);
}
uint64_t Number(const utils::Properties& p, const std::string& name, const char* fallback) {
  const auto v = p.GetProperty(name, fallback);
  Require(!v.empty() && v.find_first_not_of("0123456789") == std::string::npos,
          "invalid unsigned property");
  return std::stoull(v);
}
const uint8_t* Bytes(const std::string& s) {
  return reinterpret_cast<const uint8_t*>(s.data());
}
void PreallocateDataFile(const std::string& path, uint64_t bytes, size_t page_bytes) {
  if (!bytes) return;
  // Called only after native open initialized its logical offset allocator,
  // and before State is published to any client. Pre-sizing BEFORE native
  // open would make its allocation cursor start at the reserved file's end.
  const auto start = std::chrono::steady_clock::now();
  const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if (fd < 0) throw std::system_error(errno, std::generic_category(), "preallocation open");
  struct Close { int fd; ~Close() { ::close(fd); } } close{fd};
  struct stat before{}, after{};
  if (::fstat(fd, &before) != 0)
    throw std::system_error(errno, std::generic_category(), "preallocation stat");
  Require(S_ISREG(before.st_mode) && before.st_uid == ::geteuid() && before.st_nlink == 1,
          "preallocation requires our new private regular data file");
  // Native creation allocates/writes one root leaf at offset4096. It has
  // consumed exactly that prefix before any client can insert a record.
  Require(before.st_size == static_cast<off_t>(4096 + page_bytes),
          "preallocation requires exactly the newly initialized native root leaf");
  // A single Linux allocation call: do not emulate unsupported fallocate with
  // buffered zero writes, and do not silently fall back to a sparse file.
  if (::fallocate(fd, 0, 0, static_cast<off_t>(bytes)) != 0)
    throw std::system_error(errno, std::generic_category(), "data preallocation failed");
  if (::fstat(fd, &after) != 0)
    throw std::system_error(errno, std::generic_category(), "post-preallocation stat");
  Require(after.st_size == static_cast<off_t>(bytes) &&
          static_cast<uint64_t>(after.st_blocks) * 512 >= bytes,
          "data reservation was not fully allocated");
  std::cout << "BFTREE_PREALLOCATE bytes=" << bytes << " initial_bytes=" << before.st_size
            << " allocated_bytes=" << static_cast<uint64_t>(after.st_blocks) * 512
            << " seconds=" << std::chrono::duration<double>(
                 std::chrono::steady_clock::now() - start).count() << std::endl;
}
}

struct BfTreeDB::Config {
  std::string path;
  size_t buffer, page, segment;
  uint64_t flush_us;
  std::string wal_backend;
  bool snapshot_on_close;
  size_t min_record, max_record;
  std::string data_backend;
  size_t field_bytes;
  bool diagnostic_small;
  bool wal_enabled;
  uint64_t preallocate_bytes;
  auto Values() const {
    return std::tie(path, buffer, page, segment, flush_us, wal_backend, snapshot_on_close,
                    min_record, max_record, data_backend, field_bytes, diagnostic_small, wal_enabled,
                    preallocate_bytes);
  }
  bool operator==(const Config& other) const { return Values() == other.Values(); }
};

struct BfTreeDB::State {
  inline static std::mutex mutex;
  inline static std::weak_ptr<State> shared;
  Config config;
  BftHandle* tree = nullptr;
  std::array<uint64_t, 5> counts{};
  explicit State(Config cfg) : config(std::move(cfg)) {
    Require(!std::filesystem::exists(config.path), "database already exists");
    Require(!std::filesystem::exists(config.path + ".snapshot"), "snapshot already exists");
    tree = bft_open(config.path.c_str(), config.buffer, config.page, config.segment,
                    config.flush_us, config.wal_backend == "StdDirect" ? 1 : 0,
                    config.snapshot_on_close ? 1 : 0, config.min_record, config.max_record,
                    config.data_backend == "StdDirect" ? 0 :
                      (config.data_backend == "IoUringBlocking" ? 1 : 2), config.wal_enabled ? 1 : 0);
    Require(tree != nullptr, "native open failed");
    try {
      PreallocateDataFile(config.path, config.preallocate_bytes, config.page);
    } catch (...) {
      // A throwing constructor does not run ~State. Release the native tree,
      // but preserve the failed private file for diagnosis; never unlink it.
      bft_close(tree);
      tree = nullptr;
      throw;
    }
    std::cout << "BFTREE_CONFIG commit=ca6130715eeba872682747852b5da2cde32838aa"
              << " patches=scan_clean_mini_base,thread_local_io_rings,aligned_buffer_capacity"
              << " buffer_bytes=" << config.buffer << " page_bytes=" << config.page
              << " preallocate_bytes=" << config.preallocate_bytes
              << " min_record_bytes=" << config.min_record << " max_record_bytes=" << config.max_record
              << " wal=" << (config.wal_enabled ? "enabled" : "disabled")
              << " wal_segment_bytes=" << config.segment
              << " wal_flush_us=" << config.flush_us
              << " wal_commit=" << (config.wal_enabled ? "wait_for_write" : "none")
              << " wal_fsync_per_commit=false"
              << " data_backend=" << config.data_backend << " wal_backend=" << config.wal_backend
              << " data_direct_io=true wal_direct_io="
              << (config.wal_enabled && config.wal_backend == "StdDirect" ? "true" : "false")
              << " snapshot_on_close=" << (config.snapshot_on_close ? "true" : "false")
              << " snapshot_support=" << (config.snapshot_on_close ? "true" : "false")
              << " snapshot_backend=Std"
              << " crash_wal_recovery=" << (config.wal_enabled ? "upstream_incomplete" : "disabled")
              << " path=" << config.path;
    if (config.diagnostic_small)
      std::cout << " diagnostic_pair_bytes=32 field_payload_bytes=10";
    std::cout << std::endl;
  }
  ~State() {
    if (tree) {
      std::cerr << "BFTREE_UNCLEAN_CLOSE" << std::endl;
      bft_close(tree);
    }
  }
  void Finish() {
    // All client threads have joined before the frozen harness's Cleanup calls.
    // Native teardown always remains in measured cleanup/HWM. Omitting the
    // optional final archive also avoids enabling native snapshot machinery
    // during operations. WAL remains on; a disposable run has no clean-reopen
    // snapshot. The normal snapshot/reopen profile keeps native support on.
    std::cout << "BFTREE_CLOSE_BEGIN" << std::endl;
    if (config.snapshot_on_close) {
      std::cout << "BFTREE_SNAPSHOT_BEGIN" << std::endl;
      const auto start = std::chrono::steady_clock::now();
      bft_snapshot(tree, (config.path + ".snapshot").c_str());
      std::cout << "BFTREE_SNAPSHOT_DONE seconds="
                << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count()
                << std::endl;
    } else {
      std::cout << "BFTREE_SNAPSHOT_SKIPPED reason=explicit_disposable_benchmark" << std::endl;
    }
    bft_close(tree);
    tree = nullptr;
    std::cout << "BFTREE_STATS reads=" << counts[0] << " missing=" << counts[1]
              << " puts=" << counts[2] << " scans=" << counts[3] << " deletes=" << counts[4]
              << " clean_snapshot=" << (config.snapshot_on_close ? "true" : "false")
              << " errors=0" << std::endl;
  }
};

BfTreeDB::BfTreeDB() = default;
BfTreeDB::~BfTreeDB() = default;

BfTreeDB::Config BfTreeDB::ReadConfiguration() const {
  Require(props_ != nullptr, "missing properties");
  const auto& p = *props_;
  Require(p.GetProperty("keyencoding", "") == "uint64be", "uint64be keys required");
  const auto diagnostic = p.GetProperty("bftree.diagnostic_pair_bytes", "");
  Require(diagnostic.empty() || diagnostic == "32", "unsupported record-size diagnostic");
  const size_t field_bytes = diagnostic.empty() ? 120 : 10;
  Require(Number(p, "fieldcount", "1") == 1 && Number(p, "fieldlength", "120") == field_bytes,
          "comparison requires 120-byte field; explicit 32-byte diagnostic requires 10-byte field");
  Require(p.GetProperty("writeallfields", "true") == "true", "full-row updates required");
  const auto final_snapshot = p.GetProperty("bftree.snapshot_on_close", "true");
  Require(final_snapshot == "true" || final_snapshot == "false", "invalid final snapshot policy");
  const auto wal_enabled = p.GetProperty("bftree.wal_enabled", "true");
  Require(wal_enabled == "true" || wal_enabled == "false", "invalid WAL enabled policy");
  Config cfg{p.GetProperty("bftree.path", ""),
    Number(p, "bftree.buffer_bytes", "4294967296"),
    Number(p, "bftree.page_bytes", "16384"),
    Number(p, "bftree.wal_segment_bytes", "32768"),
    Number(p, "bftree.wal_flush_us", "10"),
    p.GetProperty("bftree.wal_backend", "Std"), final_snapshot == "true",
    Number(p, "bftree.min_record_bytes", "4"), Number(p, "bftree.max_record_bytes", "2048"),
    p.GetProperty("bftree.data_backend", "StdDirect"), field_bytes, !diagnostic.empty(), wal_enabled == "true",
    Number(p, "bftree.preallocate_bytes", "0")};
  Require(!cfg.path.empty() && std::filesystem::path(cfg.path).is_absolute(), "absolute path required");
  Require(cfg.buffer >= 1024 * 1024 && cfg.buffer % 4096 == 0 && cfg.buffer <= PTRDIFF_MAX - 4095,
          "native buffer must be 4096-byte aligned, at least 1 MiB, and fit an allocation layout");
  Require(cfg.page == 16384 || cfg.page == 32768,
          "5B comparison requires 16 or 32 KiB native pages for page-table capacity");
  // Standard comparison:8-byte key+134-byte framed value. Explicit diagnostic:
  // same8-byte key+24-byte framed value. Keep the native FFI's conservative
  // maximum >=142; only the supported minimum class and field payload shrink.
  const size_t pair_bytes = 8 + 14 + cfg.field_bytes;
  Require(cfg.min_record >= cfg.page / 4096 && cfg.min_record <= pair_bytes &&
          cfg.max_record >= 142 && cfg.max_record <= 2048, "invalid native record-size bounds");
  Require(cfg.segment >= 4096 && cfg.segment <= 1024 * 1024 && cfg.segment % 4096 == 0,
          "invalid WAL segment size");
  Require(cfg.flush_us <= 1000000, "invalid WAL flush interval");
  Require(cfg.wal_backend == "Std" || cfg.wal_backend == "StdDirect", "invalid WAL backend");
  Require(cfg.data_backend == "StdDirect" || cfg.data_backend == "IoUringBlocking" ||
          cfg.data_backend == "IoUringPolling", "invalid direct data backend");
  Require(cfg.preallocate_bytes == 0 ||
          (cfg.preallocate_bytes >= 4096 + cfg.page && cfg.preallocate_bytes % 4096 == 0 &&
           cfg.preallocate_bytes <= static_cast<uint64_t>(std::numeric_limits<off_t>::max())),
          "preallocation must be a page-aligned positive file size or zero");
  return cfg;
}
void BfTreeDB::ValidateConfiguration() { (void)ReadConfiguration(); }
void BfTreeDB::Init() {
  const auto cfg = ReadConfiguration();
  std::lock_guard guard(State::mutex);
  Require(!state_, "handle already initialized");
  state_ = State::shared.lock();
  if (state_) Require(state_->config == cfg, "shared engine configuration mismatch");
  else { state_ = std::make_shared<State>(cfg); State::shared = state_; }
  counts_.fill(0);
  encode_buffer_.reserve(14 + cfg.field_bytes);
}
void BfTreeDB::Cleanup() {
  std::lock_guard guard(State::mutex);
  if (!state_) return;
  for (size_t i = 0; i < counts_.size(); ++i) state_->counts[i] += counts_[i];
  if (state_.use_count() == 1) state_->Finish();
  state_.reset();
}

void BfTreeDB::Decode(const char* data, size_t size, const std::vector<std::string>* fields,
                      std::vector<Field>& result) const {
  auto part = [&]() {
    Require(size >= 4, "truncated row length");
    uint32_t n;
    std::memcpy(&n, data, 4); data += 4; size -= 4;
    Require(n <= size, "truncated row bytes");
    std::string v(data, n); data += n; size -= n;
    return v;
  };
  auto name = part();
  auto value = part();
  Require(size == 0 && name == "field0" && value.size() == state_->config.field_bytes,
          "invalid serialized row");
  if (!fields || std::find(fields->begin(), fields->end(), name) != fields->end())
    result.push_back({std::move(name), std::move(value)});
}

DB::Status BfTreeDB::Read(const std::string&, const std::string& key,
    const std::vector<std::string>* fields, std::vector<Field>& result) {
  Require(state_ && key.size() == 8, "invalid read handle/key");
  ++counts_[0];
  size_t length = 0;
  const int code = bft_get(state_->tree, Bytes(key), key.size(), read_buffer_.data(),
                            read_buffer_.size(), &length);
  if (code == 1) { ++counts_[1]; return kNotFound; }
  Require(code == 0, "native read failed");
  Decode(reinterpret_cast<const char*>(read_buffer_.data()), length, fields, result);
  return kOK;
}
DB::Status BfTreeDB::Insert(const std::string&, const std::string& key, std::vector<Field>& values) {
  Require(state_ && key.size() == 8, "invalid insert handle/key");
  Require(values.size() == 1 && values[0].name == "field0" &&
          values[0].value.size() == state_->config.field_bytes,
          "invalid full row");
  encode_buffer_.clear();
  for (const auto* value : {&values[0].name, &values[0].value}) {
    const auto n = static_cast<uint32_t>(value->size());
    encode_buffer_.append(reinterpret_cast<const char*>(&n), 4);
    encode_buffer_.append(*value);
  }
  Require(bft_put(state_->tree, Bytes(key), key.size(), Bytes(encode_buffer_), encode_buffer_.size()) == 0,
          "native insert failed");
  ++counts_[2];
  return kOK;
}
DB::Status BfTreeDB::Update(const std::string& table, const std::string& key, std::vector<Field>& values) {
  // Native upsert, as used by the other ordered KV bindings. No preliminary Get.
  return Insert(table, key, values);
}
DB::Status BfTreeDB::Delete(const std::string&, const std::string& key) {
  Require(state_ && key.size() == 8, "invalid delete handle/key");
  Require(bft_delete(state_->tree, Bytes(key), key.size()) == 0, "native delete failed");
  ++counts_[4];
  return kOK;
}
DB::Status BfTreeDB::Scan(const std::string&, const std::string& key, int count,
    const std::vector<std::string>* fields, std::vector<std::vector<Field>>& result) {
  if (count <= 0) return kOK;
  Require(state_ && key.size() == 8, "invalid scan handle/key");
  struct Context {
    BfTreeDB* db;
    const std::vector<std::string>* fields;
    std::vector<std::vector<Field>>* result;
    std::exception_ptr failure;
  } context{this, fields, &result, {}};
  // Never unwind a C++ exception through a Rust iterator holding a leaf lock.
  const int code = bft_scan(state_->tree, Bytes(key), key.size(), count, &context,
    [](void* opaque, const uint8_t*, size_t key_size, const uint8_t* value, size_t value_size) -> int {
      auto& c = *static_cast<Context*>(opaque);
      try {
        Require(key_size == 8, "invalid stored scan key");
        c.result->emplace_back();
        c.db->Decode(reinterpret_cast<const char*>(value), value_size, c.fields, c.result->back());
        return 0;
      } catch (...) { c.failure = std::current_exception(); return 1; }
    });
  if (context.failure) std::rethrow_exception(context.failure);
  Require(code == 0, "native scan failed");
  ++counts_[3];
  return kOK;
}

DB* NewBfTreeDB() { return new BfTreeDB; }
const bool registered_bftree = DBFactory::RegisterDB("bftree", NewBfTreeDB);
}
