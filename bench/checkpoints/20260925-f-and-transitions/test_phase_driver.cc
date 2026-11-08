#include "core/phase_driver.h"
#include "core/phase_schedule.h"
#include "core/phase_metrics.h"
#include "core/db_factory.h"
#include <condition_variable>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <set>

using namespace ycsbc;
using namespace ycsbc::phases;
namespace {
void Check(bool ok, const char *message) { if (!ok) throw std::runtime_error(message); }
struct Fixture {
  std::mutex mutex, hold_mutex;
  std::condition_variable cv;
  std::map<std::string, std::vector<DB::Field>> records;
  std::atomic<int> in_flight{0}, refs{0}, opens{0}, closes{0}, prepared{0};
  std::atomic<uint64_t> reads{0}, updates{0}, inserts{0}, scans{0};
  std::atomic<bool> hold_first{false}, held{false}, release{false};
  bool fail_reads = false;
  bool fail_inserts = false;
  bool capture_keys = false;
  std::vector<std::string> read_keys;
};
Fixture *fixture;
struct Active {
  Active() { fixture->in_flight.fetch_add(1); }
  ~Active() { fixture->in_flight.fetch_sub(1); }
};
class Fake : public DB {
 public:
  void Init() override {
    Check(!initialized, "duplicate handle Init");
    initialized = true;
    if (fixture->refs.fetch_add(1) == 0) fixture->opens.fetch_add(1);
  }
  void PrepareForRun() override {
    Check(fixture->in_flight.load() == 0, "prepare overlapped operations");
    fixture->prepared.fetch_add(1);
  }
  void Cleanup() override {
    Check(initialized, "duplicate or uninitialized cleanup");
    Check(fixture->in_flight.load() == 0, "cleanup overlapped operations");
    initialized = false;
    if (fixture->refs.fetch_sub(1) == 1) fixture->closes.fetch_add(1);
  }
  Status Read(const std::string &, const std::string &key,
              const std::vector<std::string> *, std::vector<Field> &out) override {
    Active active;
    fixture->reads.fetch_add(1);
    if (fixture->hold_first.exchange(false)) {
      fixture->held.store(true);
      fixture->cv.notify_all();
      std::unique_lock<std::mutex> lock(fixture->hold_mutex);
      fixture->cv.wait(lock, [] { return fixture->release.load(); });
    }
    if (fixture->fail_reads) return kError;
    std::lock_guard<std::mutex> lock(fixture->mutex);
    if (fixture->capture_keys) fixture->read_keys.push_back(key);
    auto it = fixture->records.find(key);
    if (it == fixture->records.end()) return kNotFound;
    out = it->second;
    return kOK;
  }
  Status Insert(const std::string &, const std::string &key, std::vector<Field> &v) override {
    Active active;
    if (fixture->fail_inserts) return kError;
    std::lock_guard<std::mutex> lock(fixture->mutex);
    Check(fixture->records.emplace(key, v).second, "duplicate insert key");
    fixture->inserts.fetch_add(1);
    return kOK;
  }
  Status Update(const std::string &, const std::string &key, std::vector<Field> &v) override {
    Active active;
    std::lock_guard<std::mutex> lock(fixture->mutex);
    auto it = fixture->records.find(key);
    if (it == fixture->records.end()) return kNotFound;
    it->second = v;
    fixture->updates.fetch_add(1);
    fixture->cv.notify_all();
    return kOK;
  }
  Status Scan(const std::string &, const std::string &key, int n,
              const std::vector<std::string> *, std::vector<std::vector<Field>> &out) override {
    Active active;
    fixture->scans.fetch_add(1);
    std::lock_guard<std::mutex> lock(fixture->mutex);
    for (auto it = fixture->records.lower_bound(key); it != fixture->records.end() && n--; ++it)
      out.push_back(it->second);
    return kOK;
  }
  Status Delete(const std::string &, const std::string &) override { return kNotImplemented; }
 private:
  bool initialized = false;
};
DB *NewFake() { return new Fake; }
const bool registered = DBFactory::RegisterDB("phase_fake", NewFake);
utils::Properties Props(const std::string &output) {
  utils::Properties p;
  for (auto kv : {std::pair{"dbname", "phase_fake"}, {"doload", "true"},
       {"dotransaction", "true"}, {"recordcount", "1000"}, {"operationcount", "0"},
       {"loadthreadcount", "2"}, {"runthreadcount", "4"}, {"fieldcount", "1"},
       {"fieldlength", "8"}, {"field_len_dist", "constant"}, {"readallfields", "true"},
       {"writeallfields", "true"}, {"insertorder", "ordered"}, {"requestdistribution", "uniform"},
       {"minscanlength", "1"}, {"maxscanlength", "10"}, {"scanlengthdistribution", "uniform"},
       {"phase.schedule", "C:100,A:100,E:100,M1:100,C:100"}, {"phase.seed", "12345"},
       {"phase.sample_ms", "10"}, {"phase.insert_budget", "100000"}}) p.SetProperty(kv.first, kv.second);
  p.SetProperty("phase.output", output);
  return p;
}
void BasicGuards() {
  for (const auto &bad : {"", "C", "C:0", "C:-1", "C:abc", "C:1,", "Q:2", "C:86400001"}) {
    bool threw = false;
    try { (void)ParseSchedule(bad); } catch (...) { threw = true; }
    Check(threw, "invalid schedule accepted");
  }
  auto s = ParseSchedule("C:10,A:20");
  Check(PhaseAt(s, 9999) == 0 && PhaseAt(s, 10000) == 1 && PhaseAt(s, 30000) == 2,
        "absolute phase boundaries incorrect");
  std::array<uint64_t, 20> a{}, b{};
  for (auto *out : {&a, &b}) {
    utils::SeedThreadLocalRandom(88);
    for (size_t i = 0; i < out->size(); ++i)
      (*out)[i] = utils::ThreadLocalRandomInt() ^ uint64_t(utils::ThreadLocalRandomDouble() * 1e12)
                  ^ utils::ThreadLocalUniformEngine()();
  }
  Check(a == b, "not all random generator families were seeded");
}
void Resume(const std::string &root) {
  Fixture f;
  fixture = &f;
  auto p = Props(root + "/resume-load.jsonl");
  p.SetProperty("phase.schedule", "C:10");
  p.SetProperty("phase.insert_budget", "0");
  Check(RunPhaseEvaluation(p) == 0, "resume fixture load failed");
  const auto original = f.records;
  p.SetProperty("phase.output", root + "/resume-read.jsonl");
  p.SetProperty("doload", "false");
  Check(RunPhaseEvaluation(p) != 0 && f.opens == 1,
        "run-only phases require explicit resume");
  p.SetProperty("phase.resume", "true");
  auto bad = p;
  bad.SetProperty("doload", "true");
  Check(RunPhaseEvaluation(bad) != 0 && f.opens == 1,
        "resume accepted a fresh-load request");
  bad = p;
  bad.SetProperty("phase.resume", "typo");
  Check(RunPhaseEvaluation(bad) != 0 && f.opens == 1,
        "resume accepted invalid boolean");
  Check(RunPhaseEvaluation(p) == 0 && f.inserts == 1000 &&
        f.records.size() == original.size() && f.opens == 2 && f.closes == 2 && f.refs == 0,
        "resume reinserted, changed or lost existing records, or leaked handles");
  for (const auto &[key, fields] : original) {
    const auto &actual = f.records.at(key);
    Check(actual.size() == fields.size(), "resume changed field count");
    for (size_t i = 0; i < fields.size(); ++i)
      Check(actual[i].name == fields[i].name && actual[i].value == fields[i].value,
            "resume overwrote existing values");
  }
  Fixture growth;
  fixture = &growth;
  Fake db;
  db.Init();
  p.SetProperty("recordcount", "5000000000");
  Workload workload;
  workload.InitBounded(p, 1);
  Check(workload.AcknowledgedKey() == 4999999999ULL &&
        workload.Execute(db, INSERT) == DB::kOK &&
        workload.AcknowledgedKey() == 5000000000ULL && growth.inserts == 1,
        "reopened growth narrowed 64-bit IDs or reset the insertion frontier");
  db.Cleanup();
}
void Locality(const std::string &root) {
  auto p = Props(root + "/locality.jsonl");
  p.SetProperty("phase.schedule", "C:100,C:100,C:100");
  p.SetProperty("phase.insert_budget", "0");
  p.SetProperty("phase.locality", "zipfian-mirror");
  p.SetProperty("phase.locality.theta", "0.8");
  p.SetProperty("phase.locality.directions", "forward,reverse,forward");
  p.SetProperty("keyencoding", "uint64be");
  p.SetProperty("insertorder", "hashed");
  Fixture f;
  fixture = &f;
  // Rejected locality profiles must not open/mutate any database.
  for (auto kv : {std::pair{"phase.locality.theta", "nan"}, {"phase.locality.theta", "1"},
       {"phase.locality.theta", "0.8garbage"}, {"phase.locality.directions", "forward"},
       {"phase.locality.directions", "forward,reverse,bad"}, {"phase.schedule", "C:1,A:1,C:1"},
       {"phase.insert_budget", "1"}, {"phase.locality", "typo"}}) {
    auto bad = p;
    bad.SetProperty(kv.first, kv.second);
    Check(RunPhaseEvaluation(bad) != 0 && f.opens == 0, "invalid locality mutated database");
  }
  Check(RunPhaseEvaluation(p) == 0, "continuous moving-locality trial failed");
  Check(f.opens == 1 && f.closes == 1 && f.prepared == 1 && f.inserts == 1000 &&
        f.updates == 0 && f.scans == 0, "locality changed lifecycle or operation mix");

  Fixture direct;
  fixture = &direct;
  direct.capture_keys = true;
  Fake db;
  db.Init();
  Workload workload;
  workload.InitBounded(p, 0);
  for (unsigned i = 0; i < 1000; ++i) Check(workload.DoInsert(db), "locality load failed");
  for (size_t phase = 0; phase < 3; ++phase) {
    utils::SeedThreadLocalRandom(9988);
    for (unsigned i = 0; i < 10000; ++i)
      Check(workload.Execute(db, READ, phase) == DB::kOK, "locality selected missing key");
  }
  auto key = [](uint64_t rank) {
    uint64_t n = utils::Hash(rank);
    std::string out(8, '\0');
    for (unsigned i = 0; i < 8; ++i) out[i] = char(n >> (56 - 8 * i));
    return out;
  };
  std::map<std::string, uint64_t> ranks;
  for (uint64_t rank = 0; rank < 1000; ++rank) ranks.emplace(key(rank), rank);
  uint64_t head = 0, tail = 0;
  for (size_t i = 0; i < 10000; ++i) {
    auto rank = ranks.at(direct.read_keys[i]);
    Check(direct.read_keys[10000 + i] == key(999 - rank), "mirror failed rank preservation");
    Check(direct.read_keys[20000 + i] == direct.read_keys[i], "return locality or seed not reproducible");
    head += rank < 100;
    tail += rank >= 900;
  }
  Check(head > 5 * tail, "popularity not concentrated at selected end");
  Check(Workload::Mirror(0, 5000000000ULL, true) == 4999999999ULL &&
        Workload::Mirror(4999999999ULL, 5000000000ULL, true) == 0,
        "5B mirror narrowed IDs or crossed loaded range");
  Check(workload.AcknowledgedKey() == 999, "read-only locality changed acknowledged frontier");
  db.Cleanup();
}
void FixedMixed(const std::string &root) {
  Fixture f;
  fixture = &f;
  auto p = Props(root + "/fixed-mixed-load.jsonl");
  p.SetProperty("phase.schedule", "C:10");
  p.SetProperty("phase.insert_budget", "0");
  Check(RunPhaseEvaluation(p) == 0, "fixed mixed setup failed");
  const auto original = f.records;
  const auto reads = f.reads.load();
  p.SetProperty("doload", "false");
  p.SetProperty("phase.resume", "true");
  p.SetProperty("phase.schedule", "M0:100");
  p.SetProperty("phase.output", root + "/fixed-mixed.jsonl");
  Check(RunPhaseEvaluation(p) == 0 && f.inserts == 1000 &&
        f.records.size() == original.size() && f.reads > reads &&
        f.updates > 0 && f.scans > 0 && f.opens == 2 && f.closes == 2 && f.refs == 0,
        "fixed mixed resume changed keyspace, omitted operations, or leaked lifecycle");
  for (const auto &[key, value] : original)
    Check(f.records.count(key) == 1, "fixed mixed lost an existing key");
}
}  // namespace

int main(int argc, char **argv) {
  try {
    Check(argc == 2, "usage: test_phase_driver existing-output-directory");
    const std::string root = argv[1];
    BasicGuards();
    Resume(root);
    Locality(root);
    FixedMixed(root);
    Fixture f;
    fixture = &f;
    auto bad = Props(root + "/invalid.jsonl");
    bad.SetProperty("phase.schedule", "C:0");
    Check(RunPhaseEvaluation(bad) != 0 && f.opens == 0, "invalid schedule touched database");
    f.hold_first.store(true);
    auto run = std::async(std::launch::async, [&] { return RunPhaseEvaluation(Props(root + "/held.jsonl")); });
    bool advanced = false;
    {
      std::unique_lock<std::mutex> lock(f.hold_mutex);
      advanced = f.cv.wait_for(lock, std::chrono::seconds(5), [&] {
        return f.held.load() && f.updates.load() > 0;
      });
    }
    f.release.store(true);
    f.cv.notify_all();
    Check(run.get() == 0, "held-operation trial failed");
    Check(advanced, "one held read prevented other clients entering write phase");
    Check(f.opens == 1 && f.closes == 1 && f.refs == 0 && f.prepared == 1,
          "database reopened or handles leaked across workload phases");
    Check(f.inserts > 1000 && f.scans > 0 && f.updates > 0, "operation classes missing");
    Fixture direct;
    fixture = &direct;
    Fake db;
    db.Init();
    Workload wl;
    auto p = Props(root + "/unused.jsonl");
    wl.InitBounded(p, 1);
    for (unsigned i = 0; i < 1000; ++i) Check(wl.DoInsert(db), "fixture load failed");
    direct.fail_reads = true;
    Check(wl.Execute(db, READMODIFYWRITE) == DB::kError && direct.updates == 0,
          "RMW read failure became a successful update");
    direct.fail_reads = false;
    Check(wl.Execute(db, INSERT) == DB::kOK && wl.AcknowledgedKey() == 1000,
          "insert frontier did not advance");
    bool exhausted = false;
    try { wl.Execute(db, INSERT); } catch (...) { exhausted = true; }
    Check(exhausted && direct.inserts == 1001, "insertion horizon not enforced before database call");
    Workload failed_insert;
    failed_insert.InitBounded(p, 1);
    direct.fail_inserts = true;
    Check(failed_insert.Execute(db, INSERT) == DB::kError && failed_insert.AcknowledgedKey() == 999,
          "failed insert published an acknowledged key");
    db.Cleanup();
    Fixture failed;
    fixture = &failed;
    failed.fail_reads = true;
    Check(RunPhaseEvaluation(Props(root + "/failed.jsonl")) != 0,
          "driver accepted failed engine calls");
    Check(failed.opens == 1 && failed.closes == 1, "failed trial leaked DB lifecycle");
    Fixture tail;
    fixture = &tail;
    tail.hold_first.store(true);
    auto tail_props = Props(root + "/tail.jsonl");
    tail_props.SetProperty("phase.schedule", "C:30");
    auto ending = std::async(std::launch::async, [&] { return RunPhaseEvaluation(tail_props); });
    bool reached_tail = false;
    {
      std::unique_lock<std::mutex> lock(tail.hold_mutex);
      reached_tail = tail.cv.wait_for(lock, std::chrono::seconds(5), [&] { return tail.held.load(); });
    }
    const bool waiting = ending.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout;
    const bool stayed_open = tail.closes == 0;
    tail.release.store(true);
    tail.cv.notify_all();
    Check(ending.get() == 0 && reached_tail && waiting && stayed_open,
          "last late call was not drained before cleanup");
    std::cout << "PASS schedule, seeded streams, continuous clients, held-call overlap, lifecycle\n";
    return 0;
  } catch (const std::exception &e) { std::cerr << e.what() << '\n'; return 1; }
}
