#include "offered_driver.h"
#include "offered_workload.h"
#include "phase_metrics.h"
#include "client.h"
#include "db_factory.h"
#include <cstdio>
#include <fcntl.h>
#include <functional>
#include <iostream>
#include <pthread.h>
#include <sstream>
#include <thread>
#include <unistd.h>

namespace ycsbc::offered {
namespace {
using phases::Clock;
using phases::Micros;
uint64_t Ns(Clock::duration d) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(d).count();
}
std::string Quote(const std::string &s) {
  std::ostringstream out;
  out << '"';
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') out << '\\' << char(c);
    else if (c < 32) out << "\\u00" << "0123456789abcdef"[c >> 4] << "0123456789abcdef"[c & 15];
    else out << char(c);
  }
  out << '"'; return out.str();
}
struct Output {
  std::FILE *file = nullptr;
  explicit Output(const std::string &path) {
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) throw utils::Exception("cannot create offered output");
    file = ::fdopen(fd, "w");
    if (!file) { ::close(fd); throw utils::Exception("offered fdopen"); }
  }
  ~Output() { if (file) std::fclose(file); }
  void Write(const std::string &s) {
    if (std::fwrite(s.data(), 1, s.size(), file) != s.size() || std::fflush(file))
      throw utils::Exception("offered output write failed");
  }
};
struct Config {
  std::vector<phases::Phase> schedule;
  std::vector<uint64_t> rates;
  uint64_t records, seed, sample_ms, capacity;
  int load_threads, run_threads;
  bool poisson;
  explicit Config(const utils::Properties &p) : schedule(phases::ParseSchedule(p.GetProperty("phase.schedule"))),
      rates(ParseRates(p.GetProperty("offered.rates"), schedule.size())) {
    auto number = [&](const char *name, const char *fallback) {
      return phases::Integer(p.GetProperty(name, fallback), name);
    };
    if (p.GetProperty("doload") != "true" || p.GetProperty("dotransaction") != "true" ||
        number("insertstart", "0") || number("limit.ops", "0") ||
        !p.GetProperty("limit.file").empty() || number("sleepafterload", "0"))
      throw utils::Exception("offered evaluation requires fresh combined load/run without legacy pacing");
    records = number("recordcount", "0");
    seed = number("phase.seed", "20260926");
    sample_ms = number("phase.sample_ms", "1000");
    capacity = number("offered.queue_capacity", "65536");
    auto threads = [&](const char *name) {
      const auto n = phases::Integer(p.GetProperty(name, p.GetProperty("threadcount", "1")), name);
      if (!n || n > 1024) throw utils::Exception("invalid offered client count");
      return int(n);
    };
    load_threads = threads("loadthreadcount"); run_threads = threads("runthreadcount");
    const auto arrivals = p.GetProperty("offered.arrivals", "poisson");
    if (arrivals != "poisson" && arrivals != "periodic") throw utils::Exception("invalid offered arrival model");
    poisson = arrivals == "poisson";
    if (records < 2 || records > UINT64_MAX / 2 || !sample_ms || sample_ms > 60000 ||
        !capacity || capacity > (1u << 20) || p.GetProperty("phase.output").empty())
      throw utils::Exception("invalid offered record count, queue, output or sampling bound");
  }
};
struct Control {
  std::mutex mutex;
  std::condition_variable cv;
  std::atomic<bool> failed{false};
  std::atomic<int> active{0}, ready{0};
  bool start = false;
  Clock::time_point epoch;
  std::string error;
  void Fail(const std::string &why) {
    { std::lock_guard<std::mutex> lock(mutex); if (error.empty()) error = why; }
    failed.store(true); cv.notify_all();
  }
};
struct Handles {
  std::vector<std::unique_ptr<phases::ObservedDB>> dbs;
  std::vector<unsigned char> initialized;
  ~Handles() {
    for (size_t i = 0; i < dbs.size(); ++i) if (initialized[i])
      try { dbs[i]->Cleanup(); } catch (...) {}
  }
  double Cleanup() {
    const auto begin = Clock::now();
    for (size_t i = 0; i < dbs.size(); ++i) if (initialized[i]) {
      initialized[i] = false;
      dbs[i]->Cleanup();
    }
    return std::chrono::duration<double>(Clock::now() - begin).count();
  }
};
struct ThreadGroup {
  std::vector<std::thread> threads;
  std::function<void()> unwind;
  explicit ThreadGroup(std::function<void()> action) : unwind(std::move(action)) {}
  ~ThreadGroup() { unwind(); Join(); }
  void Join() { for (auto &t : threads) if (t.joinable()) t.join(); }
};
struct OpMetrics {
  std::atomic<uint64_t> offered{0}, accepted{0}, rejected{0}, completed{0}, cancelled{0};
  std::atomic<uint64_t> offered_value_bytes{0}, accepted_value_bytes{0},
                        rejected_value_bytes{0}, completed_value_bytes{0};
  phases::Counter producer_lag, queue_wait, execution, response, rejection_delay;
  void Write(std::ostream &o, bool final) const {
    o << "{\"offered\":" << offered.load() << ",\"accepted\":" << accepted.load()
      << ",\"rejected\":" << rejected.load() << ",\"completed\":" << completed.load()
      << ",\"cancelled\":" << cancelled.load()
      << ",\"offered_value_bytes\":" << offered_value_bytes.load()
      << ",\"accepted_value_bytes\":" << accepted_value_bytes.load()
      << ",\"rejected_value_bytes\":" << rejected_value_bytes.load()
      << ",\"completed_value_bytes\":" << completed_value_bytes.load();
    auto counter = [&](const char *name, const phases::Counter &c) {
      o << ",\"" << name << "\":"; c.Write(o, final);
    };
    counter("producer_lag", producer_lag); counter("queue_wait", queue_wait);
    counter("execution", execution); counter("response", response);
    counter("rejection_delay", rejection_delay); o << '}';
  }
  bool Valid() const {
    if (offered.load() != accepted.load() + rejected.load() ||
        accepted.load() != completed.load() + cancelled.load() || cancelled.load()) return false;
    if (offered_value_bytes.load() != accepted_value_bytes.load() + rejected_value_bytes.load() ||
        accepted_value_bytes.load() != completed_value_bytes.load()) return false;
    for (const auto *c : {&producer_lag, &queue_wait, &execution, &response, &rejection_delay})
      if (c->overflow.load() || uint64_t(c->hist->total_count) != c->count.load()) return false;
    return producer_lag.count.load() == offered.load() && queue_wait.count.load() == completed.load() &&
           execution.count.load() == completed.load() && response.count.load() == completed.load() &&
           rejection_delay.count.load() == rejected.load();
  }
};
struct OfferedMetrics {
  std::vector<std::unique_ptr<std::array<OpMetrics, 5>>> slots;
  std::vector<std::unique_ptr<OpMetrics>> missing;
  explicit OfferedMetrics(size_t n, bool with_missing) {
    while (n--) {
      slots.emplace_back(new std::array<OpMetrics, 5>);
      if (with_missing) missing.emplace_back(new OpMetrics);
    }
  }
  OpMetrics &For(const Arrival &a) {
    return a.missing_read ? *missing.at(a.phase) : slots.at(a.phase)->at(a.op);
  }
  void Write(Output &out, const char *event, uint64_t elapsed_ns, Queue<Request> &queue, bool final) {
    std::ostringstream o;
    o << "{\"event\":" << Quote(event) << ",\"elapsed_ns\":" << elapsed_ns
      << ",\"queue_size\":" << queue.Size() << ",\"queue_peak\":" << queue.Peak() << ",\"slots\":[";
    for (size_t i = 0; i < slots.size(); ++i) {
      if (i) o << ',';
      o << "{\"slot\":" << i + 1 << ",\"ops\":{";
      for (size_t op = 0; op < 5; ++op) {
        if (op) o << ',';
        o << Quote(kOperationString[op]) << ':'; slots[i]->at(op).Write(o, final);
      }
      if (!missing.empty()) { o << ",\"READ_MISS\":"; missing[i]->Write(o, final); }
      o << "}}";
    }
    o << "]}\n"; out.Write(o.str());
  }
};
void Sample(Output &out, phases::Metrics &m, const char *event, uint64_t elapsed_us, bool final) {
  std::ostringstream text; m.Write(text, event, elapsed_us, final); out.Write(text.str());
}
void WaitUntil(Clock::time_point due, const Control &control) {
  // One independent producer may use one core at high offered rates. Record
  // its CPU and lateness; never advance the schedule to hide delayed dispatch.
  for (;;) {
    const auto now = Clock::now();
    if (now >= due || control.failed.load(std::memory_order_relaxed)) return;
    if (due - now > std::chrono::microseconds(150))
      std::this_thread::sleep_until(due - std::chrono::microseconds(100));
  }
}

int Run(utils::Properties &props) {
  Config cfg(props);
  utils::SeedThreadLocalRandom(cfg.seed);
  Workload workload;
  const auto init = Clock::now();
  workload.Init(props); // full validation before creating any database
  const auto init_us = Micros(Clock::now() - init);
  phases::Metrics metrics(cfg.schedule.size() + 1, workload.TelemetryAlphabet(),
                         workload.missing_gets().Enabled(), workload.IsGrowth());
  OfferedMetrics offered_metrics(cfg.schedule.size(), workload.missing_gets().Enabled());
  Queue<Request> queue(cfg.capacity);
  Output output(props.GetProperty("phase.output"));
  Handles handles;
  const int count = std::max(cfg.load_threads, cfg.run_threads);
  handles.initialized.resize(count, false);
  for (int i = 0; i < count; ++i) {
    std::unique_ptr<DB> db(DBFactory::CreateDB(&props, &metrics));
    if (!db) throw utils::Exception("unknown offered database adapter");
    handles.dbs.emplace_back(new phases::ObservedDB(std::move(db), metrics));
    handles.dbs.back()->ValidateConfiguration();
  }
  std::ostringstream config;
  config << "{\"event\":\"offered_config\",\"version\":3,\"seed\":" << cfg.seed
         << ",\"recordcount\":" << cfg.records << ",\"load_clients\":" << cfg.load_threads
         << ",\"run_clients\":" << cfg.run_threads << ",\"generator_init_us\":" << init_us
         << ",\"arrival_model\":" << Quote(cfg.poisson ? "poisson" : "periodic")
         << ",\"key_domain\":\"initial\",\"queue_capacity\":" << cfg.capacity
         << ",\"queue_allocation_bytes\":" << queue.Bytes()
         << ",\"workload_model\":" << Quote(workload.IsGrowth() ? "mixgraph-growth-variable" : workload.IsMixGraph() ? "mixgraph-prefix" : "ycsb")
         << ",\"key_bytes\":" << (workload.IsGrowth() ? "null" : workload.IsMixGraph() ? "48" : "8")
         << ",\"value_length_model\":" << Quote(workload.IsMixGraph() && !workload.IsGrowth() ? "mixgraph-prefix" : workload.value_lengths().Name())
         << ",\"target_mean_value_bytes\":" << (workload.IsMixGraph() && !workload.IsGrowth() ? "null" : std::to_string(workload.value_lengths().Mean()))
         << ",\"initial_value_bytes\":" << (workload.IsGrowth() ? "null" : std::to_string(workload.IsMixGraph() ? 43 : workload.value_lengths().Mean()))
         << ",\"min_value_bytes\":" << (workload.IsMixGraph() && !workload.IsGrowth() ? 0 : workload.value_lengths().Min())
         << ",\"max_value_bytes\":" << (workload.IsMixGraph() && !workload.IsGrowth() ? 1024 : workload.value_lengths().Max())
         << ",\"supplied_value_accounting\":" << (workload.VariableValues() ? "true" : "false")
         << ",\"value_size_telemetry_bytes\":" << metrics.ValueSizes().Bytes()
         << ",\"value_size_latency_semantics\":\"native-call; scan grouped by total returned field payload; log2-us bounds\""
         << ",\"missing_get_percent\":" << workload.missing_gets().Percent()
         << ",\"missing_key_bytes\":" << (workload.missing_gets().Enabled() ? 9 : 0)
         << ",\"missing_key_namespace\":\"append-a5-to-eight-byte-query\""
         << ",\"native_histogram_bytes\":" << metrics.HistogramBytes();
  if (workload.IsGrowth()) {
    config << ",\"growth\":{\"version\":1,\"insert_percent\":7,\"overwrite_percent\":7"
           << ",\"key_length_model\":\"long-tail-coordinate-v1\",\"min_key_bytes\":16,\"max_key_bytes\":256"
           << ",\"mean_key_bytes\":35.75,\"key_lengths\":[16,24,40,72,136,256],\"key_masses_of64\":[32,16,8,4,2,2]"
           << ",\"key_encoding\":\"rank-u64be,suffix-u64be,deterministic-padding\""
           << ",\"new_insert_suffix\":\"arrival-id-plus-one\",\"point_domain\":\"initial-only\""
           << ",\"scan_domain\":\"initial-and-completed-inserts\",\"initial_values_variable\":true}";
  }
  if (workload.IsMixGraph()) {
    config << ",\"mixgraph\":{\"model\":\"FAST20-A3-Prefix_dist-adapted\",\"get_percent\":83,\"put_percent\":14,\"seek_percent\":3"
           << ",\"range_count\":30,\"queried_ranks\":" << workload.MixGraph()->QueriedRanks()
           << ",\"weight_sum\":" << workload.MixGraph()->WeightSum()
           << ",\"max_reference_scan_rows\":9999,\"zero_seek_maps_to_scan_one\":true"
           << ",\"load_order\":\"complete-domain-cycle-walk-permutation\""
           << ",\"telemetry_bytes\":" << workload.MixGraphStats()->Bytes()
           << ",\"range_weights\":[";
    bool first = true;
    for (const auto& range : workload.MixGraph()->Ranges()) {
      if (!first) config << ',';
      first = false; config << range.weight;
    }
    config << "]}";
  }
  config << ",\"schedule\":[";
  for (size_t i = 0; i < cfg.schedule.size(); ++i) {
    if (i) config << ',';
    const auto &p = cfg.schedule[i];
    config << "{\"slot\":" << i + 1 << ",\"name\":" << Quote(p.name) << ",\"begin_us\":"
           << p.begin_us << ",\"end_us\":" << p.end_us << ",\"rate\":" << cfg.rates[i] << '}';
  }
  config << "]}\n"; output.Write(config.str());
  Control load;
  const auto load_begin = Clock::now();
  {
    ThreadGroup group([&] { load.failed.store(true); });
    for (int i = 0; i < cfg.load_threads; ++i) {
      ++load.active;
      try { group.threads.emplace_back([&, i] {
        try {
          NameThreadStackForMemoryLedger();
          phases::Metrics::active_slot = 0;
          handles.dbs[i]->Init(); handles.initialized[i] = true;
          const auto n = cfg.records / cfg.load_threads + (uint64_t(i) < cfg.records % cfg.load_threads);
          for (uint64_t j = 0; j < n && !load.failed.load(); ++j)
            if (!workload.DoInsert(*handles.dbs[i])) { load.Fail("offered load Insert failed"); break; }
        } catch (const std::exception &e) { load.Fail(e.what()); }
        --load.active; load.cv.notify_all();
      }); } catch (...) { --load.active; throw; }
    }
    while (load.active.load()) {
      Sample(output, metrics, "load_sample", Micros(Clock::now() - load_begin), false);
      std::unique_lock<std::mutex> lock(load.mutex);
      load.cv.wait_for(lock, std::chrono::milliseconds(cfg.sample_ms), [&] { return !load.active.load(); });
    }
    group.Join();
  }
  const auto load_us = Micros(Clock::now() - load_begin);
  Sample(output, metrics, "load_final", load_us, true);
  if (!load.error.empty() || !metrics.Valid() || metrics.Count(0, INSERT, false) != cfg.records)
    throw utils::Exception("offered load invalid: " + load.error);
  std::cout << "Load runtime(sec): " << double(load_us) / 1e6 << "\nLoad operations(ops): " << cfg.records
            << "\nLoad throughput(ops/sec): " << cfg.records * 1e6 / load_us << std::endl;
  const auto prepare = Clock::now();
  handles.dbs.front()->PrepareForRun();
  for (int i = cfg.load_threads; i < cfg.run_threads; ++i) {
    handles.dbs[i]->Init(); handles.initialized[i] = true;
  }
  output.Write("{\"event\":\"prepare_for_run\",\"elapsed_us\":" + std::to_string(Micros(Clock::now() - prepare)) + "}\n");
  Control run;
  std::atomic<bool> producer_done{false};
  uint64_t generated = 0, stream_hash = 0;
  {
    ThreadGroup group([&] { run.failed.store(true); queue.Close(); run.cv.notify_all(); });
    for (int i = 0; i < cfg.run_threads; ++i) {
      ++run.active;
      try { group.threads.emplace_back([&, i] {
        try {
          NameThreadStackForMemoryLedger();
          { std::unique_lock<std::mutex> lock(run.mutex); ++run.ready; run.cv.notify_all();
            run.cv.wait(lock, [&] { return run.start || run.failed.load(); }); }
          pthread_setname_np(pthread_self(), "ycsb-worker");
          Request request;
          while (queue.Pop(request)) {
            auto &m = offered_metrics.For(request.arrival);
            if (run.failed.load()) { ++m.cancelled; continue; }
            const auto begin = Clock::now();
            phases::Metrics::active_slot = request.arrival.phase + 1;
            phases::ExpectedMissScope expected_miss(request.arrival.missing_read);
            bool ok = false;
            try { ok = workload.Execute(*handles.dbs[i], request) == DB::kOK; }
            catch (const std::exception &e) { run.Fail(e.what()); }
            const auto end = Clock::now();
            const auto begin_ns = Ns(begin - run.epoch), end_ns = Ns(end - run.epoch);
            metrics.Logical(request.arrival.phase + 1, request.arrival.op, ok, Ns(end - begin),
                            end_ns / 1000, cfg.schedule[request.arrival.phase].end_us, request.arrival.missing_read);
            m.queue_wait.Record(begin_ns - request.enqueued_ns, true);
            m.execution.Record(Ns(end - begin), true);
            m.response.Record(end_ns - request.arrival.due_ns, true); ++m.completed;
            if (workload.VariableValues() && request.value_length)
              m.completed_value_bytes.fetch_add(request.value_length, std::memory_order_relaxed);
            if (!ok) run.Fail("offered engine operation failed");
          }
        } catch (const std::exception &e) { run.Fail(e.what()); }
        --run.active; run.cv.notify_all();
      }); } catch (...) { --run.active; throw; }
    }
    group.threads.emplace_back([&] {
      try {
        NameThreadStackForMemoryLedger();
        pthread_setname_np(pthread_self(), "ycsb-arrive");
        utils::SeedThreadLocalRandom(Random(cfg.seed, 0, 51));
        { std::unique_lock<std::mutex> lock(run.mutex); ++run.ready; run.cv.notify_all();
          run.cv.wait(lock, [&] { return run.start || run.failed.load(); }); }
        Arrivals arrivals(cfg.schedule, cfg.rates, cfg.seed, cfg.poisson);
        size_t unpublished_wakes = 0;
        while (!run.failed.load()) {
          auto a = arrivals.Next();
          if (!a) break;
          const auto due = run.epoch + std::chrono::nanoseconds(a->due_ns);
          if (Clock::now() < due) {
            queue.Notify(unpublished_wakes); unpublished_wakes = 0;
            WaitUntil(due, run);
          }
          if (run.failed.load()) break;
          axiom_bench::mixgraph::Shape producer_shape{};
          auto request = workload.Prepare(*a, &producer_shape);
          stream_hash ^= Random(request.key ^ uint64_t(request.scan_length), a->id,
                                uint64_t(request.arrival.op) + 101) ^ Random(a->due_ns, a->id, 102);
          if (workload.VariableValues() && request.value_length)
            stream_hash ^= Random(request.value_length, a->id, 103);
          if (request.arrival.missing_read) stream_hash ^= Random(1, a->id, 107);
          auto &m = offered_metrics.For(request.arrival);
          request.enqueued_ns = Ns(Clock::now() - run.epoch);
          m.producer_lag.Record(request.enqueued_ns - a->due_ns, true); ++m.offered; ++generated;
          const uint64_t supplied = workload.VariableValues() ? request.value_length : 0;
          if (supplied) m.offered_value_bytes.fetch_add(supplied, std::memory_order_relaxed);
          const bool admitted = queue.TryPush(request, false);
          workload.RecordAdmission(request, producer_shape, admitted);
          if (admitted) {
            ++m.accepted; ++unpublished_wakes;
            if (supplied) m.accepted_value_bytes.fetch_add(supplied, std::memory_order_relaxed);
          }
          else {
            ++m.rejected; m.rejection_delay.Record(Ns(Clock::now() - run.epoch) - a->due_ns, true);
            if (supplied) m.rejected_value_bytes.fetch_add(supplied, std::memory_order_relaxed);
            queue.Notify(unpublished_wakes); unpublished_wakes = 0;
          }
          // Coalesce wake syscalls only for arrivals ALREADY due. Never move
          // their clocks, deliberately delay a future arrival, or wait for a
          // batch to fill. Limit each notification group to32 ready requests.
          if (unpublished_wakes == 32) { queue.Notify(unpublished_wakes); unpublished_wakes = 0; }
        }
        queue.Notify(unpublished_wakes);
      } catch (const std::exception &e) { run.Fail(e.what()); }
      if (!run.failed.load())
        WaitUntil(run.epoch + std::chrono::microseconds(cfg.schedule.back().end_us), run);
      queue.Close(); producer_done.store(true); run.cv.notify_all();
    });
    {
      std::unique_lock<std::mutex> lock(run.mutex);
      run.cv.wait(lock, [&] { return run.ready == cfg.run_threads + 1 || run.failed.load(); });
      run.epoch = Clock::now();
      const auto unix_us = std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::system_clock::now().time_since_epoch()).count();
      output.Write("{\"event\":\"run_epoch\",\"unix_us\":" + std::to_string(unix_us) + "}\n");
      run.start = true;
    }
    run.cv.notify_all();
    std::cout << "OFFERED_RUN_STARTED rates=" << props.GetProperty("offered.rates") << std::endl;
    while (!producer_done.load() || run.active.load()) {
      offered_metrics.Write(output, "offered_sample", Ns(Clock::now() - run.epoch), queue, false);
      std::unique_lock<std::mutex> lock(run.mutex);
      run.cv.wait_for(lock, std::chrono::milliseconds(cfg.sample_ms), [&] {
        return producer_done.load() && !run.active.load();
      });
    }
    group.Join();
  }
  const auto run_us = Micros(Clock::now() - run.epoch);
  const auto cleanup_seconds = handles.Cleanup();
  Sample(output, metrics, "run_final", run_us, true);
  offered_metrics.Write(output, "offered_final", run_us * 1000, queue, true);
  if (workload.IsMixGraph()) {
    std::ostringstream shapes; workload.MixGraphStats()->Write(shapes); output.Write(shapes.str());
  }
  bool valid = run.error.empty() && metrics.Valid() && queue.Size() == 0;
  uint64_t checked_offered = 0;
  for (size_t i = 0; i < cfg.schedule.size(); ++i) {
    const auto logical = [&](Operation op) { return metrics.Count(i + 1, op, true); };
    const auto calls = [&](Operation op) { return metrics.Count(i + 1, op, false); };
    for (size_t op = 0; op < 5; ++op) {
      const auto &m = offered_metrics.slots[i]->at(op);
      valid = valid && m.Valid() && m.completed.load() == logical(static_cast<Operation>(op));
      checked_offered += m.offered.load();
    }
    if (!offered_metrics.missing.empty()) {
      const auto &m = *offered_metrics.missing[i];
      valid = valid && m.Valid() && m.completed.load() == metrics.MissingCount(i + 1, true) &&
              metrics.MissingCount(i + 1, false) == metrics.MissingCount(i + 1, true);
      checked_offered += m.offered.load();
    }
    valid = valid && calls(READ) == logical(READ) + logical(READMODIFYWRITE) &&
        calls(UPDATE) == logical(UPDATE) + logical(READMODIFYWRITE) &&
        calls(INSERT) == logical(INSERT) && calls(SCAN) == logical(SCAN) && calls(DELETE) == 0;
  }
  valid = valid && checked_offered == generated;
  std::ostringstream result;
  result << "{\"event\":\"offered_complete\",\"valid\":" << (valid ? "true" : "false")
         << ",\"error\":" << Quote(run.error) << ",\"generated\":" << generated
         << ",\"offered_stream_hash\":" << stream_hash << ",\"load_us\":" << load_us
         << ",\"run_us\":" << run_us << ",\"scheduled_us\":" << cfg.schedule.back().end_us
         << ",\"cleanup_seconds\":" << cleanup_seconds << "}\n";
  output.Write(result.str());
  std::cout << "OFFERED_COMPLETE valid=" << valid << " runtime_sec=" << double(run_us) / 1e6
            << " cleanup_sec=" << cleanup_seconds << std::endl;
  return valid ? 0 : 1;
}
}  // namespace
}  // namespace ycsbc::offered
namespace ycsbc {
int RunOfferedEvaluation(utils::Properties props) {
  try { return offered::Run(props); }
  catch (const std::exception &e) { std::cerr << "OFFERED_DRIVER_ERROR " << e.what() << std::endl; return 1; }
}
}
