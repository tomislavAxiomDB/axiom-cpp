// Native-engine qualification, not a performance result. Run only while the
// exclusive benchmark slot is idle, using a new private scratch directory.
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "wiredtiger/wiredtiger_db.h"

namespace ycsbc {
struct WTDBTestAccess {
  static int FlushLog(WTDB& db) { return db.session_->log_flush(db.session_, "sync=on"); }
};
}

namespace {
using DB = ycsbc::DB;
using WTDB = ycsbc::WTDB;
namespace fs = std::filesystem;

void Check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

ycsbc::utils::Properties Properties(const fs::path& path, unsigned fields = 1) {
  ycsbc::utils::Properties props;
  props.SetProperty("fieldcount", std::to_string(fields));
  props.SetProperty("wiredtiger.home", path.string());
  props.SetProperty("wiredtiger.cache_size", "64MB");
  props.SetProperty("wiredtiger.direct_io", "[data,log]");
  props.SetProperty("wiredtiger.blk_mgr.compressor", "none");
  props.SetProperty("wiredtiger.blk_mgr.btree.leaf_page_max", "4KB");
  props.SetProperty("wiredtiger.connection_config",
      "session_max=256,log=(enabled=true,remove=true,file_max=64MB),"
      "transaction_sync=(enabled=false),checkpoint=(wait=10),"
      "eviction=(threads_min=2,threads_max=4),mmap=false,use_environment=false,config_base=false");
  return props;
}

std::string Key(uint64_t value) {
  std::string key(8, '\0');
  for (int i = 7; i >= 0; --i) { key[i] = static_cast<char>(value); value >>= 8; }
  return key;
}

std::vector<DB::Field> Row(const std::string& value) { return {{"field0", value}}; }

void ExpectValue(WTDB& db, const std::string& key, const std::string& value) {
  std::vector<DB::Field> result;
  Check(db.Read("usertable", key, nullptr, result) == DB::kOK, "read missing key");
  Check(result.size() == 1 && result[0].name == "field0" && result[0].value == value,
        "read returned incorrect bytes");
}

void BinaryRangeAndReopen(const fs::path& root) {
  auto props = Properties(root / "binary");
  WTDB db;
  db.Cleanup();  // Handles not used by a short load must be harmless.
  db.SetProps(&props);
  db.Init();
  for (uint64_t i = 0; i < 40; i += 2) {
    auto row = Row(Key(i));
    Check(db.Insert("usertable", Key(i), row) == DB::kOK, "binary insert");
  }
  auto row = Row(std::string("replacement\0bytes", 17));
  Check(db.Update("usertable", Key(4), row) == DB::kOK, "binary overwrite");
  ExpectValue(db, Key(4), row[0].value);
  std::vector<DB::Field> missing;
  Check(db.Read("usertable", Key(3), nullptr, missing) == DB::kNotFound, "missing key");
  std::vector<std::vector<DB::Field>> rows;
  Check(db.Scan("usertable", Key(5), 3, nullptr, rows) == DB::kOK && rows.size() == 3,
        "nonexistent scan start");
  for (size_t i = 0; i < rows.size(); ++i) Check(rows[i][0].value == Key(6 + 2 * i), "scan ordering");
  rows.clear();
  Check(db.Scan("usertable", Key(38), 100, nullptr, rows) == DB::kOK && rows.size() == 1,
        "scan past end");
  rows.clear();
  Check(db.Scan("usertable", Key(0), 0, nullptr, rows) == DB::kOK && rows.empty(), "zero scan");
  Check(db.Delete("usertable", Key(0)) == DB::kOK, "delete");
  db.Cleanup();
  db.Cleanup();
  // WT11.3.1 otherwise persists use_environment in a basecfg schema that
  // rejects that same key on reopen. Explicit frozen open settings are used
  // on every open; native table metadata, WAL and recovery are unchanged.
  Check(!fs::exists(root / "binary/WiredTiger.basecfg"), "unexpected implicit base configuration");
  db.Init();
  ExpectValue(db, Key(4), row[0].value);
  Check(db.Read("usertable", Key(0), nullptr, missing) == DB::kNotFound, "delete survived reopen");
  db.Cleanup();
}

void PartialRows(const fs::path& root) {
  auto props = Properties(root / "partial", 3);
  WTDB db;
  db.SetProps(&props);
  db.Init();
  std::vector<DB::Field> row{{"field0", "zero"}, {"field1", "one"}, {"field2", "two"}};
  Check(db.Insert("usertable", Key(1), row) == DB::kOK, "partial setup");
  std::vector<DB::Field> update{{"field1", "changed"}};
  Check(db.Update("usertable", Key(1), update) == DB::kOK, "partial overwrite");
  std::vector<DB::Field> result;
  Check(db.Read("usertable", Key(1), nullptr, result) == DB::kOK, "partial read");
  Check(result.size() == 3 && result[0].value == "zero" && result[1].value == "changed" &&
        result[2].value == "two", "partial update lost unrelated fields");
  result.clear();
  std::vector<std::string> fields{"field1"};
  Check(db.Read("usertable", Key(1), &fields, result) == DB::kOK && result.size() == 1 &&
        result[0].value == "changed", "field projection");
  db.Cleanup();
}

void ConcurrentClients(const fs::path& root) {
  auto props = Properties(root / "concurrent");
  std::vector<std::unique_ptr<WTDB>> handles;
  auto add_handles = [&](size_t count) {
    while (handles.size() < count) {
      auto db = std::make_unique<WTDB>();
      db->SetProps(&props);
      db->Init();
      handles.push_back(std::move(db));
    }
  };
  auto phase = [&](size_t clients, uint64_t rounds) {
    std::vector<std::thread> workers;
    std::mutex error_mutex;
    std::string error;
    std::atomic<bool> start{false};
    for (size_t t = 0; t < clients; ++t) {
      workers.emplace_back([&, t] {
        while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
        try {
          auto& db = *handles[t];
          for (uint64_t i = 0; i < rounds; ++i) {
            const auto key = Key((uint64_t(t) << 32) | i);
            auto row = Row(key + std::string("\0value", 6));
            Check(db.Update("usertable", key, row) == DB::kOK, "concurrent full overwrite");
            ExpectValue(db, key, row[0].value);
            Check(db.Update("usertable", Key(UINT64_MAX), row) == DB::kOK, "hot-key conflict");
          }
        } catch (const std::exception& e) {
          std::lock_guard<std::mutex> guard(error_mutex);
          if (error.empty()) error = e.what();
        }
      });
    }
    start.store(true, std::memory_order_release);
    for (auto& worker : workers) worker.join();
    if (!error.empty()) throw std::runtime_error(error);
  };
  add_handles(16);
  phase(16, 128);
  // Same lifecycle as the frozen harness: load threads exit, extra handles are
  // initialized by the coordinator, and new workload threads use all handles.
  add_handles(96);
  phase(96, 1000);
  for (auto& db : handles) db->Cleanup();
  handles.front()->Init();
  for (uint64_t t = 0; t < 96; ++t) {
    const auto key = Key((t << 32) | 999);
    ExpectValue(*handles.front(), key, key + std::string("\0value", 6));
  }
  handles.front()->Cleanup();
}

void FailedInitDoesNotPoisonConnection(const fs::path& root) {
  auto bad = Properties(root / "invalid");
  bad.SetProperty("wiredtiger.cache_size", "not_a_size");
  WTDB db;
  db.SetProps(&bad);
  bool threw = false;
  try { db.Init(); } catch (const std::exception&) { threw = true; }
  Check(threw, "invalid configuration accepted");
  db.Cleanup();
  auto good = Properties(root / "after_invalid");
  db.SetProps(&good);
  db.Init();
  auto row = Row("works");
  Check(db.Update("usertable", Key(1), row) == DB::kOK, "init after failure");
  db.Cleanup();
}

void LoggedRecovery(const fs::path& root) {
  // Fork only after every preceding connection/background thread has closed.
  const pid_t child = fork();
  Check(child >= 0, "fork failed");
  if (child == 0) {
    try {
      auto props = Properties(root / "recovery");
      WTDB db;
      db.SetProps(&props);
      db.Init();
      for (uint64_t i = 0; i < 256; ++i) {
        auto row = Row(Key(i));
        Check(db.Update("usertable", Key(i), row) == DB::kOK, "recovery setup");
      }
      Check(ycsbc::WTDBTestAccess::FlushLog(db) == 0, "explicit durable log boundary");
      _exit(0);  // Deliberately no Cleanup, checkpoint-on-close or destructors.
    } catch (const std::exception& e) {
      std::cerr << "abrupt-writer failure: " << e.what() << '\n';
      _exit(2);
    }
  }
  int status = 0;
  Check(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
        "abrupt writer did not reach the logged boundary");
  auto props = Properties(root / "recovery");
  WTDB db;
  db.SetProps(&props);
  db.Init();
  for (uint64_t i = 0; i < 256; ++i) ExpectValue(db, Key(i), Key(i));
  db.Cleanup();
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Check(argc == 2, "usage: test_wiredtiger_runtime EXISTING_EMPTY_PRIVATE_DIRECTORY");
    const auto root = fs::canonical(argv[1]);
    Check(fs::is_directory(root) && fs::is_empty(root), "scratch directory is not empty");
    BinaryRangeAndReopen(root);
    PartialRows(root);
    ConcurrentClients(root);
    FailedInitDoesNotPoisonConnection(root);
    LoggedRecovery(root);
    std::cout << "PASS: binary CRUD/ranges, partial fields, 16-to-96 clients, reopen, init failure, logged recovery\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "FAIL: " << e.what() << '\n';
    return 1;
  }
}
