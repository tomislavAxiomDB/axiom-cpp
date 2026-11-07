#include "phase_driver.h"
#include "phase_schedule.h"
#include "phase_metrics.h"
#include "client.h"
#include "db_factory.h"

#include <condition_variable>
#include <cstdio>
#include <fcntl.h>
#include <iostream>
#include <mutex>
#include <sstream>
#include <thread>
#include <unistd.h>

namespace ycsbc {
namespace phases {
namespace {
std::string Quote(const std::string &s) {
  std::ostringstream o;
  o << '"';
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') o << '\\' << char(c);
    else if (c < 32) o << "\\u00" << "0123456789abcdef"[c >> 4] << "0123456789abcdef"[c & 15];
    else o << char(c);
  }
  o << '"';
  return o.str();
}
class Output {
 public:
  explicit Output(const std::string &path) {
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) throw utils::Exception("cannot exclusively create phase.output=" + path);
    file_ = ::fdopen(fd, "w");
    if (!file_) { ::close(fd); throw utils::Exception("phase output fdopen failed"); }
  }
  ~Output() { if (file_) std::fclose(file_); }
  void Write(const std::string &s) {
    if (std::fwrite(s.data(), 1, s.size(), file_) != s.size() || std::fflush(file_))
      throw utils::Exception("phase output write failed");
  }
 private:
  std::FILE *file_ = nullptr;
};
struct Config {
  std::vector<Phase> schedule;
  uint64_t records, insert_budget, seed, sample_ms;
  int load_threads, run_threads;
  bool resume;
  explicit Config(utils::Properties &p) : schedule(ParseSchedule(p.GetProperty("phase.schedule"))) {
    auto number = [&](const char *k, const char *d) { return Integer(p.GetProperty(k, d), k); };
    const auto resume_text = p.GetProperty("phase.resume", "false");
    if (resume_text != "false" && resume_text != "true")
      throw utils::Exception("phase.resume must be true or false");
    resume = resume_text == "true";
    if (p.GetProperty("dotransaction") != "true" ||
        (p.GetProperty("doload") == "true") == resume)
      throw utils::Exception("phases require -load -run, or -run with phase.resume=true for an existing keyspace");
    if (number("limit.ops", "0") || !p.GetProperty("limit.file").empty() ||
        number("sleepafterload", "0"))
      throw utils::Exception("phased mode is continuous closed-loop; no rate limiter or load sleep");
    records = number("recordcount", "0");
    insert_budget = number("phase.insert_budget", "0");
    seed = number("phase.seed", "20260925");
    sample_ms = number("phase.sample_ms", "1000");
    auto threads = [&](const char *name) {
      uint64_t n = Integer(p.GetProperty(name, p.GetProperty("threadcount", "1")), name);
      if (!n || n > 1024) throw utils::Exception("phase clients must be in [1,1024]");
      return int(n);
    };
    load_threads = threads("loadthreadcount");
    run_threads = threads("runthreadcount");
    bool inserts = false;
    for (const auto &phase : schedule) inserts = inserts || phase.weights[INSERT] != 0;
    if (records < 2 || records > UINT64_MAX - insert_budget || (inserts && !insert_budget) ||
        !sample_ms || sample_ms > 60000 || p.GetProperty("phase.output").empty())
      throw utils::Exception("invalid phase records/insertion bound/sample interval/output");
    if (number("insertstart", "0") != 0)
      throw utils::Exception("phased fresh load requires insertstart=0");
    const auto dist = p.GetProperty("requestdistribution", "uniform");
    if (dist != "zipfian" && dist != "uniform")
      throw utils::Exception("initial phase driver supports uniform or zipfian keys");
    p.SetProperty("requestdistribution.expectednewkeys", std::to_string(insert_budget));
    // Required by the legacy initializer; the explicit keyspace bound above
    // replaces its count-derived growth estimate. Not a transaction quota.
    p.SetProperty("operationcount", "0");
  }
};
uint64_t WorkerSeed(uint64_t base, uint64_t worker, bool load) {
  return utils::FNVHash64(base ^ (load ? 0x4c4f4144ULL : 0x52554eULL) ^ (worker << 32));
}
struct Control {
  std::atomic<bool> stop{false};
  std::atomic<int> active{0}, ready{0};
  std::mutex mutex;
  std::condition_variable cv;
  bool started = false;
  Clock::time_point epoch;
  std::string error;
  void Fail(const std::string &why) {
    { std::lock_guard<std::mutex> lock(mutex); if (error.empty()) error = why; }
    stop.store(true);
    cv.notify_all();
  }
};
class Workers {
 public:
  explicit Workers(Control &control) : c(control) {}
  ~Workers() { c.stop.store(true); c.cv.notify_all(); Join(); }
  void Join() { for (auto &t : threads) if (t.joinable()) t.join(); }
  std::vector<std::thread> threads;
 private:
  Control &c;
};
class Handles {
 public:
  std::vector<std::unique_ptr<ObservedDB>> dbs;
  std::vector<unsigned char> initialized;
  ~Handles() {
    for (size_t i = 0; i < dbs.size(); ++i) if (initialized[i]) {
      try { dbs[i]->Cleanup(); } catch (...) { /* primary error is already reported */ }
    }
  }
  double Cleanup() {
    const auto start = Clock::now();
    for (size_t i = 0; i < dbs.size(); ++i) if (initialized[i]) {
      // Do not retry a partially completed close after an exception.
      initialized[i] = false;
      dbs[i]->Cleanup();
    }
    return std::chrono::duration<double>(Clock::now() - start).count();
  }
};
void Sample(Output &output, Metrics &metrics, const char *event, uint64_t elapsed, bool final) {
  std::ostringstream o;
  metrics.Write(o, event, elapsed, final);
  output.Write(o.str());
}
void Monitor(Output &output, Metrics &metrics, Control &c, uint64_t sample_ms,
             Clock::time_point epoch, const char *event) {
  auto next = Clock::now();
  while (c.active.load()) {
    Sample(output, metrics, event, Micros(Clock::now() - epoch), false);
    next += std::chrono::milliseconds(sample_ms);
    std::unique_lock<std::mutex> lock(c.mutex);
    c.cv.wait_until(lock, next, [&] { return c.active.load() == 0; });
  }
}

int RunChecked(utils::Properties &props) {
  Config config(props);  // Validate complete schedule before any DB mutation.
  utils::SeedThreadLocalRandom(config.seed);
  Workload workload;
  const auto generator_start = Clock::now();
  workload.InitBounded(props, config.insert_budget);
  const auto generator_init_us = Micros(Clock::now() - generator_start);
  Metrics metrics(config.schedule.size() + 1);
  Output output(props.GetProperty("phase.output"));
  Handles handles;
  const int count = std::max(config.load_threads, config.run_threads);
  handles.initialized.resize(count, false);
  for (int i = 0; i < count; ++i) {
    std::unique_ptr<DB> db(DBFactory::CreateDB(&props, &metrics));
    if (!db) throw utils::Exception("unknown phased database adapter");
    handles.dbs.emplace_back(new ObservedDB(std::move(db), metrics));
    handles.dbs.back()->ValidateConfiguration();
  }
  std::ostringstream header;
  header << "{\"event\":\"config\",\"version\":1,\"seed\":" << config.seed
         << ",\"resume\":" << (config.resume ? "true" : "false")
         << ",\"recordcount\":" << config.records << ",\"insert_budget\":" << config.insert_budget
         << ",\"load_clients\":" << config.load_threads << ",\"run_clients\":" << config.run_threads
         << ",\"generator_init_us\":" << generator_init_us
         << ",\"locality\":" << Quote(props.GetProperty("phase.locality", "fixed"))
         << ",\"locality_theta\":" << Quote(props.GetProperty("phase.locality.theta"))
         << ",\"locality_directions\":" << Quote(props.GetProperty("phase.locality.directions"))
         << ",\"insertorder\":" << Quote(props.GetProperty("insertorder", "hashed"))
         << ",\"keyencoding\":" << Quote(props.GetProperty("keyencoding", "decimal"))
         << ",\"histogram_bytes\":" << metrics.HistogramBytes() << ",\"schedule\":[";
  for (size_t i = 0; i < config.schedule.size(); ++i) {
    if (i) header << ',';
    const auto &p = config.schedule[i];
    header << "{\"slot\":" << i + 1 << ",\"name\":" << Quote(p.name)
           << ",\"begin_us\":" << p.begin_us << ",\"end_us\":" << p.end_us << '}';
  }
  header << "],\"worker_seeds\":[";
  for (int i = 0; i < count; ++i) {
    if (i) header << ',';
    header << "{\"client\":" << i << ",\"load\":" << WorkerSeed(config.seed, i, true)
           << ",\"run\":" << WorkerSeed(config.seed, i, false) << '}';
  }
  header << "]}\n";
  output.Write(header.str());
  Control load;
  const auto load_start = Clock::now();
  {
    Workers workers(load);
    for (int i = 0; i < config.load_threads; ++i) {
      load.active.fetch_add(1);
      try {
        workers.threads.emplace_back([&, i] {
          try {
            NameThreadStackForMemoryLedger();
            utils::SeedThreadLocalRandom(WorkerSeed(config.seed, i, true));
            Metrics::active_slot = 0;
            handles.dbs[i]->Init();
            handles.initialized[i] = true;
            // Reopening must never insert or overwrite the caller's existing
            // keyspace. The acknowledged frontier starts at recordcount - 1,
            // exactly as it does after the fresh load completes.
            const uint64_t n = config.resume ? 0 :
                config.records / config.load_threads +
                (uint64_t(i) < config.records % config.load_threads);
            for (uint64_t j = 0; j < n && !load.stop.load(); ++j) {
              if (!workload.DoInsert(*handles.dbs[i])) {
                load.Fail("load Insert returned failure");
                break;
              }
            }
          } catch (const std::exception &e) { load.Fail(e.what()); }
          load.active.fetch_sub(1);
          load.cv.notify_all();
        });
      } catch (...) { load.active.fetch_sub(1); throw; }
    }
    Monitor(output, metrics, load, config.sample_ms, load_start,
            config.resume ? "reopen_sample" : "load_sample");
    workers.Join();
  }
  const auto load_us = Micros(Clock::now() - load_start);
  Sample(output, metrics, config.resume ? "reopen_final" : "load_final", load_us, true);
  if (!config.resume) std::cout << "Load runtime(sec): " << double(load_us) / 1e6 << '\n'
            << "Load operations(ops): " << metrics.Count(0, INSERT, false) << '\n'
            << "Load throughput(ops/sec): " << metrics.Count(0, INSERT, false) * 1e6 / load_us
            << std::endl;
  if (!load.error.empty() || !metrics.Valid() ||
      metrics.Count(0, INSERT, false) != (config.resume ? 0 : config.records))
    throw utils::Exception("phase initialization invalid: " + load.error);

  const auto prepare_start = Clock::now();
  handles.dbs.front()->PrepareForRun();
  for (int i = config.load_threads; i < config.run_threads; ++i) {
    handles.dbs[i]->Init();
    handles.initialized[i] = true;
  }
  const uint64_t prepare_us = Micros(Clock::now() - prepare_start);
  output.Write("{\"event\":\"prepare_for_run\",\"elapsed_us\":" + std::to_string(prepare_us) + "}\n");
  Control run;
  {
    Workers workers(run);
    for (int i = 0; i < config.run_threads; ++i) {
      run.active.fetch_add(1);
      try {
        workers.threads.emplace_back([&, i] {
          try {
            NameThreadStackForMemoryLedger();
            utils::SeedThreadLocalRandom(WorkerSeed(config.seed, i, false));
            {
              std::unique_lock<std::mutex> lock(run.mutex);
              run.ready.fetch_add(1);
              run.cv.notify_all();
              run.cv.wait(lock, [&] { return run.started || run.stop.load(); });
            }
            while (!run.stop.load()) {
              const auto begin = Clock::now();
              const size_t phase = PhaseAt(config.schedule, Micros(begin - run.epoch));
              if (phase == config.schedule.size()) break;
              const auto &p = config.schedule[phase];
              const Operation op = p.Select(utils::ThreadLocalRandomDouble());
              Metrics::active_slot = phase + 1;
              bool ok = false;
              std::string error;
              try {
                ok = workload.Execute(*handles.dbs[i], op, phase) == DB::kOK;
                if (!ok) error = std::string("failed logical ") + kOperationString[op];
              } catch (const std::exception &e) { error = e.what(); }
              const auto end = Clock::now();
              metrics.Logical(phase + 1, op, ok,
                  std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count(),
                  Micros(end - run.epoch), p.end_us);
              if (!ok) { run.Fail(error); break; }
            }
          } catch (const std::exception &e) { run.Fail(e.what()); }
          run.active.fetch_sub(1);
          run.cv.notify_all();
        });
      } catch (...) { run.active.fetch_sub(1); throw; }
    }
    {
      std::unique_lock<std::mutex> lock(run.mutex);
      run.cv.wait(lock, [&] { return run.ready.load() == config.run_threads || run.stop.load(); });
      run.epoch = Clock::now();
      const auto wall_us = std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::system_clock::now().time_since_epoch()).count();
      output.Write("{\"event\":\"run_epoch\",\"unix_us\":" + std::to_string(wall_us) +
                   ",\"steady_us\":" + std::to_string(Micros(run.epoch.time_since_epoch())) + "}\n");
      run.started = true;
    }
    run.cv.notify_all();
    std::cout << "PHASE_RUN_STARTED schedule=" << props.GetProperty("phase.schedule") << std::endl;
    Monitor(output, metrics, run, config.sample_ms, run.epoch, "run_sample");
    workers.Join();
  }
  const uint64_t run_us = Micros(Clock::now() - run.epoch);
  // Enter engine close promptly after clients join. Do not let histogram
  // formatting admit optional background work after foreground completion.
  const double cleanup_seconds = handles.Cleanup();
  Sample(output, metrics, "run_final", run_us, true);
  bool counts_match = true;
  for (size_t slot = 1; slot <= config.schedule.size(); ++slot) {
    const auto logical = [&](Operation op) { return metrics.Count(slot, op, true); };
    const auto calls = [&](Operation op) { return metrics.Count(slot, op, false); };
    counts_match = counts_match && calls(INSERT) == logical(INSERT) &&
        calls(READ) == logical(READ) + logical(READMODIFYWRITE) &&
        calls(UPDATE) == logical(UPDATE) + logical(READMODIFYWRITE) &&
        calls(SCAN) == logical(SCAN) && calls(DELETE) == 0;
  }
  const bool valid = run.error.empty() && metrics.Valid() && counts_match;
  std::ostringstream end;
  end << "{\"event\":\"complete\",\"valid\":" << (valid ? "true" : "false")
      << ",\"error\":" << Quote(run.error) << ",\"load_us\":" << load_us
      << ",\"run_us\":" << run_us << ",\"scheduled_us\":" << config.schedule.back().end_us
      << ",\"cleanup_seconds\":" << cleanup_seconds
      << ",\"call_counts_match\":" << (counts_match ? "true" : "false")
      << ",\"acknowledged_last_key\":" << workload.AcknowledgedKey() << "}\n";
  output.Write(end.str());
  std::cout << "PHASE_COMPLETE valid=" << valid << " runtime_sec=" << double(run_us) / 1e6
            << " cleanup_sec=" << cleanup_seconds << std::endl;
  return valid ? 0 : 1;
}
}  // namespace
}  // namespace phases

int RunPhaseEvaluation(utils::Properties props) {
  try { return phases::RunChecked(props); }
  catch (const std::exception &e) {
    std::cerr << "PHASE_DRIVER_ERROR " << e.what() << std::endl;
    return 1;
  }
}
}  // namespace ycsbc
