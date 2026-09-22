#include "leanstore_db.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <exception>
#include <iostream>
#include <limits>
#include <mutex>
#include <span>
#include <stdexcept>
#include <thread>
#include <typeindex>

#include "core/db_factory.h"
#include "leanstore/leanstore.h"
#include "utils/utils.h"

namespace ycsbc {
namespace {
struct YcsbRelation {};

void Require(bool ok, const char* message) {
  if (!ok) throw utils::Exception(std::string("[leanstore] ") + message);
}

uint64_t Number(const utils::Properties& props, const std::string& name,
                const std::string& fallback) {
  const std::string value = props.GetProperty(name, fallback);
  Require(!value.empty() && value.find_first_not_of("0123456789") == std::string::npos,
          "missing or invalid unsigned configuration value");
  return std::stoull(value);
}

std::span<u8> KeyBytes(const std::string& key) {
  // The upstream API takes mutable spans but does not change input key bytes.
  return {reinterpret_cast<u8*>(const_cast<char*>(key.data())), key.size()};
}
}  // namespace

struct LeanStoreDB::Config {
  std::string path;
  uint64_t physical_gib, virtual_gib, wal_mib, queue_mib;
  unsigned workers, fields;
  size_t field_length;
  bool recover;
  bool operator==(const Config&) const = default;
};

struct LeanStoreDB::State {
  inline static std::mutex mutex;
  inline static std::weak_ptr<State> shared;
  inline static bool closed_in_process = false;
  Config config;
  std::unique_ptr<leanstore::LeanStore> engine;
  leanstore::KVInterface* tree = nullptr;
  unsigned next_slot = 0;
  struct alignas(64) Slot {
    std::mutex owner;
    uint64_t completed = 0;  // Protected by owner; maintenance is not a client operation.
  };
  std::unique_ptr<Slot[]> slots;
  std::atomic<bool> failed{false};
  std::mutex failure_mutex;
  std::exception_ptr failure;
  std::jthread idle_maintenance;

  explicit State(const Config& cfg) : config(cfg), slots(std::make_unique<Slot[]>(cfg.workers)) {
    // Global engine flags are immutable while this shared connection exists.
    FLAGS_db_path = cfg.path;
    FLAGS_worker_count = cfg.workers;
    FLAGS_worker_pin_thread = false;
    FLAGS_page_provider_thread = 0;
    FLAGS_uring_iopool = false;
    // The native default is SINGLE_ISSUER, which binds submissions to the
    // creating kernel task. YCSB joins load threads and uses new run threads.
    // Slots remain exclusively owned, but must permit this sequential handoff.
    leanstore::storage::LibaioInterface::uring_flags = 0;
    FLAGS_bm_virtual_gb = cfg.virtual_gib;
    FLAGS_bm_physical_gb = cfg.physical_gib;
    FLAGS_blob_enable = false;
    FLAGS_wal_enable = true;
    FLAGS_wal_variant = static_cast<unsigned>(leanstore::LoggingVariant::VECTOR);
    FLAGS_wal_fsync = false;  // Logged asynchronous writes, as in the Rocks run.
    FLAGS_wal_buffer_size_mb = cfg.wal_mib;
    FLAGS_txn_queue_size_mb = cfg.queue_mib;
    FLAGS_wal_stealing_group_size = std::min(8U, cfg.workers);
    FLAGS_txn_commit_group_size = std::min(2U, cfg.workers);
    FLAGS_txn_commit_variant = static_cast<int>(leanstore::transaction::CommitProtocol::AUTONOMOUS_COMMIT);
    FLAGS_txn_default_isolation_level = "ru";  // Only implemented native level.
    FLAGS_wal_enable_recovery = cfg.recover;
    FLAGS_wal_instant_recovery = false;
    FLAGS_wal_recovery_threads = std::min(16U, cfg.workers);
    FLAGS_txn_debug = false;
    FLAGS_wal_debug = false;

    engine = std::make_unique<leanstore::LeanStore>();
    engine->RegisterTable(std::type_index(typeid(YcsbRelation)), 0);
    tree = engine->RetrieveIndex(std::type_index(typeid(YcsbRelation)));
    engine->worker_pool.JoinAll();
    std::cout << "LEANSTORE_CONFIG workers=" << cfg.workers
              << " physical_gib=" << cfg.physical_gib << " virtual_gib=" << cfg.virtual_gib
              << " wal_buffer_mib=" << cfg.wal_mib << " txn_queue_mib=" << cfg.queue_mib
              << " metadata_bytes_per_data_page="
              << sizeof(leanstore::buffer::BufferFrame) + sizeof(leanstore::sync::PageState)
              << " wal=enabled wal_fsync=false direct_io=true page_bytes=4096"
              << " client_dispatch=direct uring_single_issuer=false"
              << " idle_slot_maintenance_ms=10"
              << " commit=autonomous wal_variant=vector isolation=ru recover=" << cfg.recover
              << " path=" << cfg.path << std::endl;
    idle_maintenance = std::jthread([this](std::stop_token stop) {
      // Autonomous commit's eviction floor includes ALL registered slots,
      // including clients that have finished their finite YCSB operation count.
      // An idle slot must continue publishing real flushed progress. Never
      // raise the global floor by fiat, nor touch a slot owned by a transaction.
      std::vector<uint64_t> observed(config.workers, 0);
      try {
        while (!stop.stop_requested() && !failed.load(std::memory_order_acquire)) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
          for (unsigned id = 0; id < config.workers && !stop.stop_requested(); ++id) {
            std::unique_lock owner(slots[id].owner, std::try_to_lock);
            if (!owner.owns_lock()) continue;
            const auto completed = slots[id].completed;
            if (completed != observed[id]) {
              observed[id] = completed;
              continue;  // Client made progress since the last observation.
            }
            if (failed.load(std::memory_order_acquire)) return;
            leanstore::LeanStore::worker_thread_id = id;
            auto& logger = engine->log_manager->LocalLogWorker();
            const auto sync = leanstore::recovery::LogManager::global_sync_to_this_gsn.load();
            const bool advance = sync > logger.GetCurrentGSN();
            const bool dirty = logger.log_buffer.wal_cursor != logger.log_buffer.write_cursor.load();
            if (!advance && !dirty) continue;
            // Flush the existing prefix and drain this group's queue first.
            // A native empty transaction then imports the sync GSN and logs it;
            // recovery sees the same ordered WAL evidence as normal commits.
            logger.WorkerStealsLog(true);
            engine->log_manager->TriggerGroupCommit(id / FLAGS_txn_commit_group_size);
            if (advance) {
              engine->StartTransaction();
              engine->CommitTransaction();
              logger.WorkerStealsLog(true);
              engine->log_manager->TriggerGroupCommit(id / FLAGS_txn_commit_group_size);
            }
          }
        }
      } catch (...) {
        std::lock_guard guard(failure_mutex);
        failure = std::current_exception();
        failed.store(true, std::memory_order_release);
      }
    });
  }

  void CheckFailure() {
    if (!failed.load(std::memory_order_acquire)) return;
    std::lock_guard guard(failure_mutex);
    if (failure) std::rethrow_exception(failure);
    Require(false, "a client operation failed; native transaction abort is unsupported");
  }

  void Finish() {
    idle_maintenance.request_stop();
    if (idle_maintenance.joinable()) idle_maintenance.join();
    CheckFailure();
    // All YCSB clients have joined before Cleanup. Native pool workers were
    // idle throughout both phases; only now return their slots to native jobs.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    for (;;) {
      for (unsigned i = 0; i < config.workers; ++i) {
        engine->worker_pool.ScheduleSyncJob(i, [&] {
          engine->log_manager->LocalLogWorker().WorkerStealsLog(true);
        });
      }
      for (unsigned i = 0; i < engine->log_manager->NumberOfCommitExecutor(); ++i) {
        engine->worker_pool.ScheduleSyncJob(i * FLAGS_txn_commit_group_size, [&, i] {
          engine->log_manager->TriggerGroupCommit(i);
        });
      }
      bool pending = false;
      for (unsigned i = 0; i < config.workers; ++i) {
        engine->worker_pool.ScheduleSyncJob(i, [&] {
          auto& logger = engine->log_manager->LocalLogWorker();
          pending |= logger.log_buffer.wal_cursor != logger.log_buffer.write_cursor.load();
          auto inspect = [&](auto&) { pending = true; return false; };
          logger.precommitted_queue.LoopElements(logger.precommitted_queue.CurrentTail(), inspect);
          logger.precommitted_queue_rfa.LoopElements(logger.precommitted_queue_rfa.CurrentTail(), inspect);
        });
      }
      if (!pending) break;
      Require(std::chrono::steady_clock::now() < deadline, "cleanup WAL/commit drain timed out");
      std::this_thread::yield();
    }
    const int fd = open(config.path.c_str(), O_RDWR);
    Require(fd >= 0, "open for final durability boundary failed");
    const int sync_status = fdatasync(fd);
    const int close_status = close(fd);
    Require(sync_status == 0 && close_status == 0, "final storage sync failed");
    std::cout << "LEANSTORE_FINAL data_gib=" << engine->DBSize()
              << " allocated_gib=" << engine->AllocatedSize()
              << " wal_gib=" << engine->WALSize() << " drained=true" << std::endl;
    engine->Shutdown();
    closed_in_process = true;
  }
};

struct LeanStoreDB::Operation {
  State& state;
  State::Slot& slot;
  std::unique_lock<std::mutex> owner;
  int exceptions = std::uncaught_exceptions();
  Operation(State& shared_state, unsigned id)
      : state(shared_state), slot(state.slots[id]), owner(slot.owner) {
    state.CheckFailure();
    leanstore::LeanStore::worker_thread_id = id;
  }
  ~Operation() {
    // Upstream cannot abort an interrupted transaction. Do not silently lend
    // that slot to maintenance or another operation after an exception.
    if (std::uncaught_exceptions() != exceptions) state.failed.store(true, std::memory_order_release);
    ++slot.completed;
  }
};

LeanStoreDB::LeanStoreDB() = default;
LeanStoreDB::~LeanStoreDB() = default;

LeanStoreDB::Config LeanStoreDB::ReadConfiguration() const {
  Require(props_ != nullptr, "properties are required");
  Config cfg;
  cfg.path = props_->GetProperty("leanstore.db_path", "");
  Require(!cfg.path.empty(), "leanstore.db_path is required");
  cfg.physical_gib = Number(*props_, "leanstore.buffer_gib", "");
  cfg.virtual_gib = Number(*props_, "leanstore.virtual_gib", "");
  cfg.wal_mib = Number(*props_, "leanstore.wal_buffer_mib", "10");
  cfg.queue_mib = Number(*props_, "leanstore.txn_queue_mib", "10");
  const uint64_t load_workers = Number(*props_, "loadthreadcount", "96");
  const uint64_t workers = Number(*props_, "runthreadcount", "96");
  // Native eviction uses a flushed-GSN floor across every registered worker.
  // Registering 96 slots but running only 16 load clients would strand the
  // floor at the 80 unused slots. Use all slots in both benchmark phases.
  Require(load_workers == workers, "native logged mode requires equal load/run client counts");
  Require(workers >= 1 && workers < leanstore::MAX_NUMBER_OF_WORKER, "unsupported worker count");
  cfg.workers = static_cast<unsigned>(workers);
  Require(workers % std::min(uint64_t(8), workers) == 0 &&
          workers % std::min(uint64_t(2), workers) == 0, "worker count must fit native commit groups");
  const auto fields = Number(*props_, "fieldcount", "1");
  const auto length = Number(*props_, "fieldlength", "120");
  Require(fields > 0 && fields <= 100 && length > 0 && length <= 4096, "invalid fixed row size");
  cfg.fields = static_cast<unsigned>(fields);
  cfg.field_length = static_cast<size_t>(length);
  Require(props_->GetProperty("field_len_dist", "constant") == "constant" &&
          props_->GetProperty("writeallfields", "false") == "true",
          "this binding requires constant-length full-row updates");
  Require(cfg.physical_gib > 0 && cfg.virtual_gib >= cfg.physical_gib &&
          cfg.wal_mib > 0 && cfg.queue_mib > 0, "invalid pool or log/queue budget");
  const auto recover = props_->GetProperty("leanstore.recover", "false");
  Require(recover == "true" || recover == "false", "invalid recover flag");
  cfg.recover = recover == "true";
  return cfg;
}

void LeanStoreDB::ValidateConfiguration() { (void)ReadConfiguration(); }

void LeanStoreDB::Init() {
  std::lock_guard<std::mutex> lock(State::mutex);
  Require(!state_, "handle already initialized");
  auto cfg = ReadConfiguration();
  field_count_ = cfg.fields;
  value_length_ = 0;
  for (unsigned i = 0; i < field_count_; ++i) {
    value_length_ += 8 + std::string("field").size() + std::to_string(i).size() + cfg.field_length;
  }
  Require(value_length_ + 8 <= leanstore::storage::BTreeNode::MAX_RECORD_SIZE,
          "serialized row exceeds native inline-record size");
  auto state = State::shared.lock();
  if (!state) {
    // Upstream retains process-global VM regions. Each benchmark/reopen gate
    // uses a fresh process so retained mappings cannot hide memory cost.
    Require(!State::closed_in_process, "reopen must use a new process");
    state = std::make_shared<State>(cfg);
    State::shared = state;
  } else {
    Require(state->config == cfg, "clients disagree about engine configuration");
  }
  Require(state->next_slot < cfg.workers, "too many client handles");
  worker_id_ = state->next_slot++;
  state_ = std::move(state);
}

void LeanStoreDB::Cleanup() {
  std::lock_guard<std::mutex> lock(State::mutex);
  if (!state_) return;
  if (state_.use_count() == 1) state_->Finish();
  state_.reset();
}

LeanStoreDB::Operation LeanStoreDB::Enter() {
  Require(state_ != nullptr, "operation on an uninitialized client");
  // Native pool jobs remain idle. The slot mutex permits sequential handoff
  // between a YCSB client and maintenance, never concurrent WAL/I/O ownership.
  return Operation(*state_, worker_id_);
}

std::string LeanStoreDB::Encode(const std::vector<Field>& values) const {
  Require(values.size() == field_count_, "partial-row writes are unsupported");
  std::string encoded;
  encoded.reserve(value_length_);
  for (const auto& field : values) {
    Require(field.name.size() <= UINT32_MAX && field.value.size() <= UINT32_MAX, "field too large");
    uint32_t size = static_cast<uint32_t>(field.name.size());
    encoded.append(reinterpret_cast<const char*>(&size), sizeof(size));
    encoded.append(field.name);
    size = static_cast<uint32_t>(field.value.size());
    encoded.append(reinterpret_cast<const char*>(&size), sizeof(size));
    encoded.append(field.value);
  }
  Require(encoded.size() == value_length_, "row length changed in a fixed-size workload");
  return encoded;
}

void LeanStoreDB::Decode(const char* data, size_t size, const std::vector<std::string>* fields,
                         std::vector<Field>& result) const {
  unsigned decoded = 0;
  auto part = [&]() {
    Require(size >= sizeof(uint32_t), "truncated row length");
    uint32_t length;
    std::memcpy(&length, data, sizeof(length));
    data += sizeof(length);
    size -= sizeof(length);
    Require(length <= size, "truncated row data");
    std::string value(data, length);
    data += length;
    size -= length;
    return value;
  };
  while (size) {
    auto name = part();
    auto value = part();
    ++decoded;
    if (!fields || std::find(fields->begin(), fields->end(), name) != fields->end()) {
      result.push_back({std::move(name), std::move(value)});
    }
  }
  Require(decoded == field_count_, "incorrect field count");
}

DB::Status LeanStoreDB::Read(const std::string&, const std::string& key,
                            const std::vector<std::string>* fields, std::vector<Field>& result) {
  auto operation = Enter();
  state_->engine->StartTransaction();
  std::string encoded;
  const bool found = state_->tree->LookUp(KeyBytes(key), [&](std::span<const u8> bytes) {
    // Optimistic native lookup may retry its callback. Replace, do not append.
    encoded.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  });
  state_->engine->CommitTransaction();
  if (!found) return kNotFound;
  Decode(encoded.data(), encoded.size(), fields, result);
  return kOK;
}

DB::Status LeanStoreDB::Scan(const std::string&, const std::string& key, int length,
                            const std::vector<std::string>* fields,
                            std::vector<std::vector<Field>>& result) {
  if (length <= 0) return kOK;
  auto operation = Enter();
  state_->engine->StartTransaction();
  int count = 0;
  state_->tree->ScanAscending(KeyBytes(key), [&](std::span<u8>, std::span<u8> bytes) {
    result.emplace_back();
    Decode(reinterpret_cast<const char*>(bytes.data()), bytes.size(), fields, result.back());
    return ++count < length;
  });
  state_->engine->CommitTransaction();
  return kOK;
}

DB::Status LeanStoreDB::Insert(const std::string&, const std::string& key, std::vector<Field>& values) {
  auto operation = Enter();
  auto encoded = Encode(values);
  Require(key.size() + encoded.size() <= leanstore::storage::BTreeNode::MAX_RECORD_SIZE,
          "key and row exceed the native inline-record limit");
  state_->engine->StartTransaction();
  state_->tree->Insert(KeyBytes(key), {reinterpret_cast<const u8*>(encoded.data()), encoded.size()});
  state_->engine->CommitTransaction();
  return kOK;
}

DB::Status LeanStoreDB::Update(const std::string&, const std::string& key, std::vector<Field>& values) {
  auto operation = Enter();
  auto encoded = Encode(values);
  state_->engine->StartTransaction();
  // One native leaf update and full after-image WAL. No adapter lookup, row
  // deserialize, delete/reinsert pair, or per-operation worker dispatch.
  const bool found = state_->tree->UpdateInPlace(KeyBytes(key), [&](std::span<u8> bytes) {
    Require(bytes.size() == encoded.size(), "stored fixed-size row length differs");
    std::memcpy(bytes.data(), encoded.data(), encoded.size());
  }, nullptr);
  state_->engine->CommitTransaction();
  return found ? kOK : kNotFound;
}

DB::Status LeanStoreDB::Delete(const std::string&, const std::string& key) {
  auto operation = Enter();
  state_->engine->StartTransaction();
  const bool found = state_->tree->Remove(KeyBytes(key));
  state_->engine->CommitTransaction();
  return found ? kOK : kNotFound;
}

DB* NewLeanStoreDB() { return new LeanStoreDB; }
const bool registered_leanstore = DBFactory::RegisterDB("leanstore", NewLeanStoreDB);
}  // namespace ycsbc
