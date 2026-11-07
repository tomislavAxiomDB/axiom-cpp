#include "growth_driver.h"
#include "client.h"
#include "db_factory.h"
#include "phase_metrics.h"
#include "phase_schedule.h"

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <fcntl.h>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <unistd.h>

namespace ycsbc {
namespace {
using Clock = std::chrono::steady_clock;
class GrowthWorkload : public CoreWorkload {
 public:
  DB::Status InsertAt(DB& db, uint64_t number) {
    const auto key = BuildKeyName(number);
    std::vector<DB::Field> values;
    BuildValues(values);
    return db.Insert(table_name_, key, values);
  }
};
struct Control {
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> completed{0};
  std::atomic<unsigned> active{0};
  std::mutex mutex;
  std::condition_variable cv;
  bool start = false;
  std::string error;
  void Fail(const std::string& why) {
    { std::lock_guard<std::mutex> lock(mutex); if (error.empty()) error = why; }
    stop.store(true);
    cv.notify_all();
  }
};
struct Handles {
  std::vector<std::unique_ptr<phases::ObservedDB>> dbs;
  size_t initialized = 0;
  void Close() {
    while (initialized) dbs[--initialized]->Cleanup();
  }
  ~Handles() {
    while (initialized) { try { dbs[--initialized]->Cleanup(); } catch (...) {} }
  }
};
struct Workers {
  Control& control;
  std::vector<std::thread> threads;
  void Join() { for (auto& thread : threads) if (thread.joinable()) thread.join(); }
  ~Workers() { control.stop.store(true); control.cv.notify_all(); Join(); }
};
struct Output {
  FILE* file = nullptr;
  explicit Output(const std::string& path) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) throw utils::Exception("cannot exclusively create growth.output");
    file = ::fdopen(fd, "w");
    if (!file) { ::close(fd); throw utils::Exception("growth output fdopen failed"); }
  }
  void Write(const std::string& text) {
    if (std::fwrite(text.data(), 1, text.size(), file) != text.size() || std::fflush(file))
      throw utils::Exception("growth output write failed");
  }
  ~Output() { if (file) std::fclose(file); }
};
int RunChecked(utils::Properties& props) {
  auto number = [&](const char* name, const char* fallback) {
    return phases::Integer(props.GetProperty(name, fallback), name);
  };
  const uint64_t records = number("recordcount", "0");
  const uint64_t additions = number("growth.records", "0");
  const uint64_t clients = number("runthreadcount", props.GetProperty("threadcount", "1").c_str());
  const uint64_t interval = number("status.interval", "10");
  const uint64_t seed = number("phase.seed", "20260925");
  if (!records || !additions || additions > UINT64_MAX - records || !clients || clients > 1024 ||
      !interval || interval > 60 || props.GetProperty("growth.output").empty() ||
      props.GetProperty("doload", "false") != "false" || props.GetProperty("dotransaction") != "true" ||
      props.ContainsKey("phase.schedule") || props.ContainsKey("offered.rates") ||
      number("limit.ops", "0") || !props.GetProperty("limit.file").empty())
    throw utils::Exception("growth requires an existing keyspace, fixed append count, -run and no other workload/rate mode");
  for (const char* name : {"readproportion", "updateproportion", "scanproportion", "readmodifywriteproportion"})
    if (std::stod(props.GetProperty(name, "0")) != 0) throw utils::Exception("growth accepts only inserts");
  if (std::stod(props.GetProperty("insertproportion", "1")) != 1)
    throw utils::Exception("growth insert proportion must equal one");

  // Reuse the established key/value codec and DB adapter. The key chooser is
  // unused: disjoint uint64 ranges cover exactly [records, records+additions).
  // No acknowledgement window or readable frontier exists during pure growth.
  auto workload_props = props;
  workload_props.SetProperty("requestdistribution.expectednewkeys", "0");
  GrowthWorkload workload;
  workload.Init(workload_props);
  phases::Metrics metrics(2);
  Output output(props.GetProperty("growth.output"));
  Handles handles;
  for (uint64_t i = 0; i != clients; ++i) {
    std::unique_ptr<DB> db(DBFactory::CreateDB(&props, &metrics));
    if (!db) throw utils::Exception("unknown growth database adapter");
    handles.dbs.emplace_back(new phases::ObservedDB(std::move(db), metrics));
    handles.dbs.back()->ValidateConfiguration();
  }
  for (auto& db : handles.dbs) { db->Init(); ++handles.initialized; }
  handles.dbs.front()->PrepareForRun();
  output.Write("{\"event\":\"growth_config\",\"records_before\":" + std::to_string(records) +
      ",\"insert_count\":" + std::to_string(additions) + ",\"clients\":" + std::to_string(clients) + "}\n");
  Control control;
  auto started = Clock::now();
  {
    Workers workers{control, {}};
    for (uint64_t i = 0; i != clients; ++i) {
      const uint64_t count = additions / clients + (i < additions % clients);
      const uint64_t begin = records + i * (additions / clients) + std::min(i, additions % clients);
      control.active.fetch_add(1);
      try {
        workers.threads.emplace_back([&, i, begin, count] {
          try {
            NameThreadStackForMemoryLedger();
            utils::SeedThreadLocalRandom(utils::FNVHash64(seed ^ (i << 32)));
            phases::Metrics::active_slot = 1;
            { std::unique_lock<std::mutex> lock(control.mutex);
              control.cv.wait(lock, [&] { return control.start || control.stop.load(); }); }
            for (uint64_t n = 0; n != count && !control.stop.load(); ++n) {
              if (workload.InsertAt(*handles.dbs[i], begin + n) != DB::kOK) {
                control.Fail("growth Insert returned failure");
                break;
              }
              control.completed.fetch_add(1, std::memory_order_relaxed);
            }
          } catch (const std::exception& error) { control.Fail(error.what()); }
          catch (...) { control.Fail("unknown growth worker exception"); }
          control.active.fetch_sub(1);
          control.cv.notify_all();
        });
      } catch (...) { control.active.fetch_sub(1); throw; }
    }
    { std::lock_guard<std::mutex> lock(control.mutex); started = Clock::now(); control.start = true; }
    control.cv.notify_all();
    while (control.active.load()) {
      const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count();
      output.Write("{\"event\":\"growth_sample\",\"completed\":" + std::to_string(control.completed.load()) +
                   ",\"elapsed_us\":" + std::to_string(elapsed) + "}\n");
      std::unique_lock<std::mutex> lock(control.mutex);
      control.cv.wait_for(lock, std::chrono::seconds(interval), [&] { return control.active.load() == 0; });
    }
    workers.Join();
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count();
  const auto cleanup = Clock::now();
  handles.Close(); // Every worker has joined before any DB handle is released.
  const auto cleanup_us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - cleanup).count();
  const bool valid = control.error.empty() && control.completed.load() == additions && metrics.Valid() &&
                     metrics.Count(1, INSERT, false) == additions;
  output.Write("{\"event\":\"growth_complete\",\"valid\":" + std::string(valid ? "true" : "false") +
      ",\"completed\":" + std::to_string(control.completed.load()) + ",\"elapsed_us\":" + std::to_string(elapsed) +
      ",\"cleanup_us\":" + std::to_string(cleanup_us) + ",\"records_after\":" +
      std::to_string(valid ? records + additions : records) + "}\n");
  std::cout << "GROWTH_COMPLETE valid=" << valid << " inserts=" << control.completed.load()
            << " runtime_sec=" << double(elapsed) / 1e6 << " cleanup_sec=" << double(cleanup_us) / 1e6 << '\n';
  if (!control.error.empty()) std::cerr << "growth failed: " << control.error << '\n';
  return valid ? 0 : 1;
}
}
int RunGrowthEvaluation(utils::Properties props) {
  try { return RunChecked(props); }
  catch (const std::exception& error) { std::cerr << "growth failed: " << error.what() << '\n'; return 1; }
}
}
