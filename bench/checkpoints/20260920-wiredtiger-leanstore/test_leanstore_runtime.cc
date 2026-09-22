// Separate fresh processes for create/recover: upstream owns process-global
// virtual mappings. This is a correctness gate, never a scored benchmark.
#include <atomic>
#include <array>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "leanstore/leanstore_db.h"
#include "recovery/log_manager.h"

namespace {
using DB = ycsbc::DB;
using Binding = ycsbc::LeanStoreDB;
constexpr unsigned kClients = 96;

void Check(bool good, const char* message) {
  if (!good) throw std::runtime_error(message);
}

std::string Key(uint64_t number) {
  std::string result(8, '\0');
  for (int i = 7; i >= 0; --i) { result[i] = static_cast<char>(number); number >>= 8; }
  return result;
}

std::string Value(uint64_t key, uint64_t generation) {
  return Key(key) + Key(generation) + std::string(104, static_cast<char>(key % 251));
}

std::vector<DB::Field> Row(uint64_t key, uint64_t generation = 0) {
  return {{"field0", Value(key, generation)}};
}

ycsbc::utils::Properties Properties(const std::string& path, bool recover) {
  ycsbc::utils::Properties result;
  result.SetProperty("leanstore.db_path", path);
  result.SetProperty("leanstore.buffer_gib", "1");
  result.SetProperty("leanstore.virtual_gib", "4");
  result.SetProperty("leanstore.wal_buffer_mib", "1");
  result.SetProperty("leanstore.txn_queue_mib", "1");
  result.SetProperty("leanstore.recover", recover ? "true" : "false");
  result.SetProperty("loadthreadcount", "96");
  result.SetProperty("runthreadcount", "96");
  result.SetProperty("fieldcount", "1");
  result.SetProperty("fieldlength", "120");
  result.SetProperty("field_len_dist", "constant");
  result.SetProperty("writeallfields", "true");
  return result;
}

void Expect(Binding& db, uint64_t number, uint64_t generation) {
  std::vector<DB::Field> row;
  Check(db.Read("usertable", Key(number * 2), nullptr, row) == DB::kOK, "expected record missing");
  Check(row.size() == 1 && row[0].name == "field0" &&
        row[0].value == Value(number, generation), "record bytes differ");
}

template<class Function>
void Phase(const char* name, const Function& fn) {
  // Qualification-only telemetry: distinguish client-exit tails from a
  // stalled WAL/eviction floor without changing the shared benchmark harness.
  struct alignas(64) Counter { std::atomic<uint64_t> value{0}; };
  std::array<Counter, kClients> completed;
  std::vector<std::thread> threads;
  std::atomic<bool> start{false};
  std::atomic<unsigned> exited{0};
  std::mutex errors_mutex;
  std::string error;
  for (unsigned id = 0; id < kClients; ++id) {
    threads.emplace_back([&, id] {
      while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
      try { fn(id, completed[id].value); }
      catch (const std::exception& ex) {
        std::lock_guard<std::mutex> guard(errors_mutex);
        if (error.empty()) error = ex.what();
      }
      exited.fetch_add(1, std::memory_order_relaxed);
    });
  }
  const auto begin = std::chrono::steady_clock::now();
  auto report = [&] {
    uint64_t total = 0;
    for (const auto& counter : completed) total += counter.value.load(std::memory_order_relaxed);
    std::cerr << "LEAN_GATE_PROGRESS phase=" << name << " records=" << total
              << " elapsed_s=" << std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count()
              << " finished_clients=" << exited.load(std::memory_order_relaxed)
              << " flushed_gsn=" << leanstore::recovery::LogManager::global_min_gsn_flushed.load()
              << " sync_gsn=" << leanstore::recovery::LogManager::global_sync_to_this_gsn.load()
              << std::endl;
  };
  report();
  std::jthread observer([&](std::stop_token stop) {
    while (!stop.stop_requested()) {
      std::this_thread::sleep_for(std::chrono::seconds(1));
      if (!stop.stop_requested()) report();
    }
  });
  start.store(true, std::memory_order_release);
  for (auto& thread : threads) thread.join();
  observer.request_stop();
  observer.join();
  report();
  if (!error.empty()) throw std::runtime_error(error);
}

void ConfigurationGates(const std::string& path) {
  for (const auto& [key, value] : std::vector<std::pair<std::string, std::string>>{
      {"loadthreadcount", "16"}, {"writeallfields", "false"},
      {"field_len_dist", "uniform"}, {"leanstore.buffer_gib", "0"}}) {
    auto props = Properties(path, false);
    props.SetProperty(key, value);
    Binding db;
    db.SetProps(&props);
    bool rejected = false;
    try { db.ValidateConfiguration(); } catch (const std::exception&) { rejected = true; }
    Check(rejected, "invalid native configuration accepted");
    db.Cleanup();
  }
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Check(argc == 4, "usage: test_leanstore_runtime create|recover PRIVATE_REGULAR_FILE RECORD_COUNT");
    const std::string mode = argv[1];
    Check(mode == "create" || mode == "recover", "invalid mode");
    const auto path = std::filesystem::canonical(argv[2]);
    Check(std::filesystem::is_regular_file(path) &&
          std::filesystem::file_size(path) >= (32ULL << 30), "expected private fixture of at least 32 GiB");
    const auto records = std::stoull(argv[3]);
    Check(records >= 1000 && records <= 12000000, "qualification count out of bounds");
    ConfigurationGates(path.string());
    auto props = Properties(path.string(), mode == "recover");
    std::vector<std::unique_ptr<Binding>> clients;
    for (unsigned id = 0; id < kClients; ++id) {
      auto db = std::make_unique<Binding>();
      db->SetProps(&props);
      db->ValidateConfiguration();
      db->Init();
      clients.push_back(std::move(db));
    }
    if (mode == "create") {
      // Deterministic retired-worker regression: 16 clients finish before the
      // other 80 can fill the pool. The same complete key set is verified below.
      std::atomic<unsigned> retired{0};
      constexpr unsigned short_clients = 16;
      Phase("insert", [&](unsigned id, std::atomic<uint64_t>& progress) {
        if (id < short_clients) {
          auto row = Row(id);
          Check(clients[id]->Insert("usertable", Key(id * 2), row) == DB::kOK, "short insert failed");
          progress.fetch_add(1, std::memory_order_relaxed);
          retired.fetch_add(1, std::memory_order_release);
          return;
        }
        while (retired.load(std::memory_order_acquire) != short_clients) std::this_thread::yield();
        for (uint64_t key = id; key < records; key += kClients - short_clients) {
          auto row = Row(key);
          Check(clients[id]->Insert("usertable", Key(key * 2), row) == DB::kOK, "insert failed");
          progress.fetch_add(1, std::memory_order_relaxed);
        }
      });
      // Joined load threads are gone. New OS threads reuse the same client
      // handles and I/O slots, as in the unchanged combined YCSB harness.
      Phase("update-delete", [&](unsigned id, std::atomic<uint64_t>& progress) {
        for (uint64_t key = id; key < records; key += kClients) {
          Expect(*clients[id], key, 0);
          if (key % 7 == 0) {
            Check(clients[id]->Delete("usertable", Key(key * 2)) == DB::kOK, "delete failed");
          } else if (key % 3 == 0) {
            auto row = Row(key, 1);
            Check(clients[id]->Update("usertable", Key(key * 2), row) == DB::kOK, "in-place update failed");
          }
          progress.fetch_add(1, std::memory_order_relaxed);
        }
      });
    }
    Phase("verify", [&](unsigned id, std::atomic<uint64_t>& progress) {
      for (uint64_t key = id; key < records; key += kClients) {
        if (key % 7 != 0) {
          Expect(*clients[id], key, key % 3 == 0 ? 1 : 0);
        } else {
          std::vector<DB::Field> result;
          Check(clients[id]->Read("usertable", Key(key * 2), nullptr, result) == DB::kNotFound,
                "deleted record reappeared");
        }
        progress.fetch_add(1, std::memory_order_relaxed);
      }
    });
    std::cerr << "LEAN_GATE_PHASE ranges" << std::endl;
    auto& db = *clients.front();
    std::vector<std::vector<DB::Field>> rows;
    Check(db.Scan("usertable", Key(5), 100, nullptr, rows) == DB::kOK && rows.size() == 100,
          "scan from missing key failed");
    uint64_t expected = 3;
    for (const auto& row : rows) {
      while (expected % 7 == 0) ++expected;
      Check(row.size() == 1 && row[0].value == Value(expected, expected % 3 == 0 ? 1 : 0),
            "range ordering or payload differs");
      ++expected;
    }
    rows.clear();
    Check(db.Scan("usertable", Key(0), 0, nullptr, rows) == DB::kOK && rows.empty(), "zero scan failed");
    Check(db.Scan("usertable", Key(records * 2), 100, nullptr, rows) == DB::kOK && rows.empty(),
          "past-end scan failed");
    auto absent_row = Row(records + 1);
    Check(db.Update("usertable", Key(records * 2 + 1), absent_row) == DB::kNotFound,
          "missing update status differs");
    std::cerr << "LEAN_GATE_PHASE drain" << std::endl;
    for (auto& client : clients) { client->Cleanup(); client->Cleanup(); }
    std::cout << "PASS: " << mode << " records=" << records
              << " clients=96 binary CRUD/ranges, fresh-thread handoff, WAL drain\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "FAIL: " << ex.what() << '\n';
    return 1;
  }
}
