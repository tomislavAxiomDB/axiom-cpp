#include "core/offered_driver.h"
#include "core/offered_workload.h"
#include "core/db_factory.h"
#include <chrono>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <thread>

using namespace ycsbc;
namespace {
void Check(bool ok, const char *why) { if (!ok) throw std::runtime_error(why); }
struct Fixture {
  std::mutex mutex, hold_mutex;
  std::condition_variable cv;
  std::map<std::string, std::vector<DB::Field>> data;
  std::atomic<int> refs{0}, opens{0}, closes{0}, prepared{0}, active{0};
  std::atomic<bool> hold{false}, held{false}, release{false};
  std::atomic<uint64_t> updates{0}, scans{0}, inserts{0}, reads{0};
  bool fail_reads = false;
  bool fast_reads = false;
  bool missing_positive = false, hit_negative = false, dirty_negative = false;
  offered::ValueLengths lengths;
};
Fixture *fixture;
struct ReleaseHeld {
  Fixture &target;
  ~ReleaseHeld() { target.release = true; target.cv.notify_all(); }
};
struct Active { Active() { ++fixture->active; } ~Active() { --fixture->active; } };
class Fake : public DB {
 public:
  void Init() override {
    Check(!initialized_, "duplicate Init"); initialized_ = true;
    if (fixture->refs.fetch_add(1) == 0) ++fixture->opens;
  }
  void PrepareForRun() override { Check(!fixture->active, "prepare overlapped load"); ++fixture->prepared; }
  void Cleanup() override {
    Check(initialized_ && !fixture->active, "cleanup with live calls or invalid handle");
    initialized_ = false;
    if (fixture->refs.fetch_sub(1) == 1) ++fixture->closes;
  }
  Status Read(const std::string &, const std::string &key, const std::vector<std::string> *,
              std::vector<Field> &out) override {
    Active active; ++fixture->reads;
    if (fixture->hold.exchange(false)) {
      fixture->held = true; fixture->cv.notify_all();
      std::unique_lock<std::mutex> lock(fixture->hold_mutex);
      fixture->cv.wait(lock, [] { return fixture->release.load(); });
    }
    if (fixture->fail_reads) return kError;
    if (key.size() == 9) {
      if (fixture->hit_negative) { out.push_back({"field0", std::string(120, 'x')}); return kOK; }
      if (fixture->dirty_negative) out.push_back({"field0", "invalid missing payload"});
      return kNotFound;
    }
    if (fixture->missing_positive) return kNotFound;
    if (fixture->fast_reads) { out.push_back(FastValue(key, 0)); return kOK; }
    std::lock_guard<std::mutex> lock(fixture->mutex);
    const auto it = fixture->data.find(key);
    if (it == fixture->data.end()) return kNotFound;
    out = it->second; return kOK;
  }
  Status Insert(const std::string &, const std::string &key, std::vector<Field> &v) override {
    if (fixture->fast_reads) { ++fixture->inserts; return kOK; }
    Active active; std::lock_guard<std::mutex> lock(fixture->mutex);
    Check(fixture->data.emplace(key, v).second, "duplicate offered insert identity");
    ++fixture->inserts; return kOK;
  }
  Status Update(const std::string &, const std::string &key, std::vector<Field> &v) override {
    if (fixture->fast_reads) { ++fixture->updates; return kOK; }
    Active active; std::lock_guard<std::mutex> lock(fixture->mutex);
    const auto it = fixture->data.find(key);
    if (it == fixture->data.end()) return kNotFound;
    it->second = v; ++fixture->updates; return kOK;
  }
  Status Scan(const std::string &, const std::string &key, int n, const std::vector<std::string> *,
              std::vector<std::vector<Field>> &out) override {
    if (fixture->fast_reads) {
      while (n-- > 0) out.push_back({FastValue(key, uint64_t(n))});
      ++fixture->scans; return kOK;
    }
    Active active; std::lock_guard<std::mutex> lock(fixture->mutex);
    for (auto it = fixture->data.lower_bound(key); it != fixture->data.end() && n--; ++it) out.push_back(it->second);
    ++fixture->scans; return kOK;
  }
  Status Delete(const std::string &, const std::string &) override { return kNotImplemented; }
 private:
  static Field FastValue(const std::string& key, uint64_t row) {
    uint64_t id = 0;
    for (const auto c : key) id = id * 257 + static_cast<unsigned char>(c);
    return {"field0", std::string(fixture->lengths.Draw(998877, id + row, true), 'x')};
  }
  bool initialized_ = false;
};
DB *Create() { return new Fake; }
const bool registered = DBFactory::RegisterDB("offered_fake", Create);
utils::Properties Props(const std::string &output) {
  utils::Properties p;
  for (auto kv : {std::pair{"dbname", "offered_fake"}, {"doload", "true"}, {"dotransaction", "true"},
       {"recordcount", "1000"}, {"loadthreadcount", "2"}, {"runthreadcount", "4"},
       {"fieldcount", "1"}, {"fieldlength", "120"}, {"field_len_dist", "constant"},
       {"readallfields", "true"}, {"writeallfields", "true"}, {"keyencoding", "uint64be"},
       {"insertorder", "hashed"}, {"requestdistribution", "uniform"}, {"minscanlength", "1"},
       {"maxscanlength", "10"}, {"phase.schedule", "C:100,M1:100,C:100"}, {"phase.seed", "998877"},
       {"phase.sample_ms", "10"}, {"offered.rates", "10000,10000,10000"},
       {"offered.arrivals", "periodic"}, {"offered.queue_capacity", "4096"}, {"offered.key_domain", "initial"}})
    p.SetProperty(kv.first, kv.second);
  p.SetProperty("phase.output", output); return p;
}
void Lifecycle(const Fixture &f) {
  Check(f.opens == 1 && f.closes == 1 && f.refs == 0 && f.prepared == 1, "offered lifecycle");
}
}
int main(int argc, char **argv) {
  try {
    Check((argc >= 2 && argc <= 6),
          "test_offered_driver output-directory [--calibrate [rate] | --calibrate-variable MODEL PROFILE RATE | --calibrate-missing PERCENT RATE]");
    const std::string root = argv[1];
    if (argc == 5) {
      Check(std::string(argv[2]) == "--calibrate-missing", "unknown missing calibration mode");
      Fixture fast; fixture = &fast; fast.fast_reads = true;
      auto p = Props(root + "/calibration.jsonl"); fast.lengths.Init(p);
      p.SetProperty("offered.missing_get_percent", argv[3]);
      p.SetProperty("runthreadcount", "96"); p.SetProperty("loadthreadcount", "16");
      p.SetProperty("phase.schedule", "C:5000"); p.SetProperty("offered.rates", argv[4]);
      p.SetProperty("offered.arrivals", "poisson"); p.SetProperty("requestdistribution", "zipfian");
      p.SetProperty("phase.sample_ms", "1000"); p.SetProperty("offered.queue_capacity", "65536");
      Check(RunOfferedEvaluation(p) == 0, "missing generator accounting failed"); Lifecycle(fast);
      return 0;
    }
    if (argc == 6) {
      Check(std::string(argv[2]) == "--calibrate-variable", "unknown variable calibration mode");
      Fixture fast; fixture = &fast; fast.fast_reads = true;
      auto p = Props(root + "/calibration.jsonl");
      p.SetProperty("offered.value_lengths", argv[3]); fast.lengths.Init(p);
      Check(fast.lengths.Variable(), "variable generator gate requires a variable model");
      const std::string profile = argv[4];
      Check(profile == "C" || profile == "M1", "unknown variable generator profile");
      p.SetProperty("runthreadcount", "96"); p.SetProperty("loadthreadcount", "16");
      p.SetProperty("phase.schedule", profile + ":5000"); p.SetProperty("offered.rates", argv[5]);
      p.SetProperty("offered.arrivals", "poisson"); p.SetProperty("requestdistribution", "zipfian");
      p.SetProperty("maxscanlength", "100"); p.SetProperty("phase.sample_ms", "1000");
      p.SetProperty("offered.queue_capacity", "65536");
      Check(RunOfferedEvaluation(p) == 0, "variable generator accounting failed"); Lifecycle(fast);
      return 0;
    }
    if (argc >= 3) {
      const bool zipfian = std::string(argv[2]) == "--calibrate-zipfian";
      Check(std::string(argv[2]) == "--calibrate" || zipfian, "unknown test mode");
      Fixture fast; fixture = &fast; fast.fast_reads = true;
      auto p = Props(root + "/calibration.jsonl");
      fast.lengths.Init(p);
      p.SetProperty("runthreadcount", "96");
      p.SetProperty("phase.schedule", "C:2000,C:2000,C:2000,C:2000");
      p.SetProperty("offered.rates", "100000,200000,400000,800000");
      if (zipfian) p.SetProperty("requestdistribution", "zipfian");
      if (argc == 4) {
        p.SetProperty("phase.schedule", "C:5000");
        p.SetProperty("offered.rates", argv[3]);
      }
      p.SetProperty("offered.arrivals", "poisson");
      p.SetProperty("phase.sample_ms", "1000");
      p.SetProperty("offered.queue_capacity", "65536");
      Check(RunOfferedEvaluation(p) == 0, "generator calibration accounting failed");
      Lifecycle(fast);
      return 0;
    }
    Fixture malformed; fixture = &malformed;
    for (auto kv : {std::pair{"offered.rates", "0,1,1"}, {"offered.queue_capacity", "0"},
         {"offered.rates", "1000"}, {"offered.arrivals", "unknown"}, {"offered.key_domain", "growing"},
         {"offered.value_lengths", "unknown"},
         {"offered.missing_get_percent", "10"}, // this default profile contains mixed traffic
         {"offered.missing_get_percent", "11"},
         {"field_len_dist", "uniform"}, {"phase.schedule", "C:0"}, {"runthreadcount", "0"}}) {
      auto p = Props(root + "/invalid.jsonl"); p.SetProperty(kv.first, kv.second);
      Check(RunOfferedEvaluation(p) != 0 && malformed.opens == 0, "invalid offered config touched database");
    }
    Fixture mixed; fixture = &mixed;
    Check(RunOfferedEvaluation(Props(root + "/mixed.jsonl")) == 0, "mixed offered run failed");
    Lifecycle(mixed);
    Check(mixed.inserts > 1000 && mixed.updates > 0 && mixed.scans > 0, "missing mixed operation types");
    Fixture replay; fixture = &replay;
    auto p = Props(root + "/replay.jsonl"); p.SetProperty("runthreadcount", "1");
    Check(RunOfferedEvaluation(p) == 0, "different-worker replay failed"); Lifecycle(replay);

    for (const auto* model : {"uniform-mean120", "long-tail-mean120"}) {
      Fixture variable; fixture = &variable;
      auto varied = Props(root + "/" + model + ".jsonl");
      varied.SetProperty("offered.value_lengths", model);
      Check(RunOfferedEvaluation(varied) == 0, "variable mixed run failed");
      Lifecycle(variable);
      Check(variable.updates > 0 && variable.scans > 0 && variable.inserts > 1000,
            "variable profile missed an operation class");
      offered::ValueLengths shape; shape.Init(varied);
      bool different = false;
      for (const auto& item : variable.data) {
        Check(item.second.size() == 1 && item.second[0].name == "field0", "variable field encoding changed");
        const auto length = item.second[0].value.size();
        Check(length >= shape.Min() && length <= shape.Max(), "variable record out of bounds");
        different |= length != 120;
      }
      Check(different, "variable profile silently produced constant values");
      Fixture other_worker; fixture = &other_worker;
      varied.SetProperty("phase.output", root + "/" + model + "-replay.jsonl");
      varied.SetProperty("runthreadcount", "1");
      Check(RunOfferedEvaluation(varied) == 0, "variable replay failed");
      Lifecycle(other_worker);
    }

    Fixture held; fixture = &held; held.hold = true;
    p = Props(root + "/held.jsonl");
    p.SetProperty("phase.schedule", "C:40,C:40"); p.SetProperty("offered.rates", "1000,1000");
    p.SetProperty("runthreadcount", "1"); p.SetProperty("offered.queue_capacity", "4");
    auto run = std::async(std::launch::async, [&] { return RunOfferedEvaluation(p); });
    ReleaseHeld release_on_error{held}; // declared AFTER future: unblock before its destructor waits
    {
      std::unique_lock<std::mutex> lock(held.hold_mutex);
      Check(held.cv.wait_for(lock, std::chrono::seconds(3), [&] { return held.held.load(); }), "read was not held");
    }
    const bool draining = run.wait_for(std::chrono::milliseconds(130)) == std::future_status::timeout;
    const bool still_open = held.closes == 0;
    held.release = true; held.cv.notify_all();
    Check(run.get() == 0 && draining && still_open, "late accepted calls not drained before close");
    Lifecycle(held);
    Fixture unheld; fixture = &unheld;
    p.SetProperty("phase.output", root + "/unheld.jsonl");
    Check(RunOfferedEvaluation(p) == 0, "unheld replay failed"); Lifecycle(unheld);

    Fixture variable_held; fixture = &variable_held; variable_held.hold = true;
    p = Props(root + "/variable-held.jsonl");
    p.SetProperty("offered.value_lengths", "long-tail-mean120");
    p.SetProperty("phase.schedule", "M1:40,M1:40");
    p.SetProperty("offered.rates", "1000,1000");
    p.SetProperty("runthreadcount", "1");
    p.SetProperty("offered.queue_capacity", "4");
    auto variable_run = std::async(std::launch::async, [&] { return RunOfferedEvaluation(p); });
    ReleaseHeld release_variable_on_error{variable_held};
    {
      std::unique_lock<std::mutex> lock(variable_held.hold_mutex);
      Check(variable_held.cv.wait_for(lock, std::chrono::seconds(3),
            [&] { return variable_held.held.load(); }), "variable read was not held");
    }
    const bool variable_draining = variable_run.wait_for(std::chrono::milliseconds(130)) ==
                                   std::future_status::timeout;
    variable_held.release = true; variable_held.cv.notify_all();
    Check(variable_run.get() == 0 && variable_draining, "variable accepted work was not drained");
    Lifecycle(variable_held);
    Fixture variable_unheld; fixture = &variable_unheld;
    p.SetProperty("phase.output", root + "/variable-unheld.jsonl");
    Check(RunOfferedEvaluation(p) == 0, "variable overload replay failed");
    Lifecycle(variable_unheld);

    for (const auto* percent : {"0", "10", "50", "100"}) {
      for (const auto* workers : {"1", "4"}) {
        Fixture missing; fixture = &missing;
        auto m = Props(root + "/missing-" + percent + "-w" + workers + ".jsonl");
        m.SetProperty("phase.schedule", "C:100,C:100"); m.SetProperty("offered.rates", "10000,10000");
        m.SetProperty("offered.missing_get_percent", percent); m.SetProperty("runthreadcount", workers);
        Check(RunOfferedEvaluation(m) == 0, "expected missing-Get trial failed"); Lifecycle(missing);
        Check(missing.data.size() == 1000, "negative queries changed loaded keyspace");
        for (const auto& row : missing.data) Check(row.first.size() == 8, "changed stored-key width");
      }
    }
    for (const auto* fault : {"missing-positive", "hit-negative", "dirty-negative", "error-negative"}) {
      Fixture broken; fixture = &broken;
      const std::string mode = fault;
      broken.missing_positive = mode == "missing-positive";
      broken.hit_negative = mode == "hit-negative";
      broken.dirty_negative = mode == "dirty-negative";
      broken.fail_reads = mode == "error-negative";
      auto m = Props(root + "/" + mode + ".jsonl");
      m.SetProperty("phase.schedule", "C:100"); m.SetProperty("offered.rates", "10000");
      m.SetProperty("offered.missing_get_percent", broken.missing_positive ? "10" : "100");
      Check(RunOfferedEvaluation(m) != 0, "incorrect native outcome accepted as a missing Get");
      Lifecycle(broken);
    }
    Fixture missing_held; fixture = &missing_held; missing_held.hold = true;
    p = Props(root + "/missing-held.jsonl");
    p.SetProperty("phase.schedule", "C:40,C:40"); p.SetProperty("offered.rates", "1000,1000");
    p.SetProperty("offered.missing_get_percent", "50");
    p.SetProperty("runthreadcount", "1"); p.SetProperty("offered.queue_capacity", "4");
    auto missing_run = std::async(std::launch::async, [&] { return RunOfferedEvaluation(p); });
    ReleaseHeld release_missing_on_error{missing_held};
    {
      std::unique_lock<std::mutex> lock(missing_held.hold_mutex);
      Check(missing_held.cv.wait_for(lock, std::chrono::seconds(3),
            [&] { return missing_held.held.load(); }), "missing-profile read was not held");
    }
    const bool missing_draining = missing_run.wait_for(std::chrono::milliseconds(130)) ==
                                  std::future_status::timeout;
    const bool missing_still_open = missing_held.closes == 0;
    missing_held.release = true; missing_held.cv.notify_all();
    Check(missing_run.get() == 0 && missing_draining && missing_still_open,
          "expected-missing accepted calls not drained before close"); Lifecycle(missing_held);
    Fixture missing_unheld; fixture = &missing_unheld;
    p.SetProperty("phase.output", root + "/missing-unheld.jsonl");
    Check(RunOfferedEvaluation(p) == 0, "missing overload replay failed"); Lifecycle(missing_unheld);

    Fixture failed; fixture = &failed; failed.fail_reads = true;
    Check(RunOfferedEvaluation(Props(root + "/failed.jsonl")) != 0, "failed engine call counted as success");
    Lifecycle(failed);
    std::cout << "PASS offered mixed semantics, malformed config, overload, late drain, replay and engine failure\n";
  } catch (const std::exception &e) { std::cerr << e.what() << '\n'; return 1; }
}
