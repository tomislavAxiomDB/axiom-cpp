// Reuse the established fake DB and lifecycle harness, not another adapter.
#define main LegacyOfferedTestMain
#include "test_offered_driver.cc"
#undef main

namespace {
bool calibrating = false;
class MixFake : public Fake {
 public:
  Status Scan(const std::string& t, const std::string& key, int n,
              const std::vector<std::string>* f, std::vector<std::vector<Field>>& out) override {
    // Generator-only gate: an empty result is permitted at EOF. Real native
    // tests separately verify every ordered row; this is not DB throughput.
    if (calibrating) { ++fixture->scans; return kOK; }
    return Fake::Scan(t, key, n, f, out);
  }
};
DB* CreateMix() { return new MixFake; }
const bool mix_registered = DBFactory::RegisterDB("mixgraph_fake", CreateMix);
utils::Properties MixProps(const std::string& path) {
  auto p = Props(path);
  p.SetProperty("dbname", "mixgraph_fake");
  p.SetProperty("offered.workload_model", "mixgraph-prefix");
  p.SetProperty("fieldlength", "43");
  p.SetProperty("phase.schedule", "M1:100,M1:100,M1:100");
  return p;
}
}
int main(int argc, char** argv) {
  try {
    Check(argc == 2 || argc == 4, "test_mixgraph_driver DIRECTORY [--calibrate RATE]");
    const std::string root = argv[1];
    if (argc == 4) {
      Check(std::string(argv[2]) == "--calibrate", "unknown MixGraph gate");
      calibrating = true;
      Fixture fast; fixture = &fast; fast.fast_reads = true;
      auto p = MixProps(root + "/calibration.jsonl"); fast.lengths.Init(p);
      p.SetProperty("runthreadcount", "96"); p.SetProperty("loadthreadcount", "16");
      p.SetProperty("phase.schedule", "M1:5000"); p.SetProperty("offered.rates", argv[3]);
      p.SetProperty("offered.arrivals", "poisson"); p.SetProperty("phase.sample_ms", "1000");
      p.SetProperty("offered.queue_capacity", "65536");
      Check(RunOfferedEvaluation(p) == 0, "MixGraph generator accounting failed");
      Lifecycle(fast); return 0;
    }
    Fixture invalid; fixture = &invalid;
    for (auto item : {std::pair{"fieldlength", "120"}, {"requestdistribution", "zipfian"},
         {"recordcount", "999"}, {"offered.value_lengths", "uniform-mean120"},
         {"offered.missing_get_percent", "10"}, {"phase.schedule", "C:100,M1:100,C:100"},
         {"offered.workload_model", "unknown"}}) {
      auto p = MixProps(root + "/invalid.jsonl"); p.SetProperty(item.first, item.second);
      Check(RunOfferedEvaluation(p) != 0 && invalid.opens == 0, "malformed MixGraph touched DB");
    }
    for (int workers : {4, 1}) {
      Fixture f; fixture = &f;
      auto p = MixProps(root + "/w" + std::to_string(workers) + ".jsonl");
      p.SetProperty("runthreadcount", std::to_string(workers));
      Check(RunOfferedEvaluation(p) == 0, "MixGraph fake content/lifecycle failure"); Lifecycle(f);
      Check(f.inserts == 1000 && f.data.size() == 1000 && f.updates > 0 && f.scans > 0 && f.reads > 0,
            "MixGraph changed population or omitted operation class");
      unsigned rank = 0;
      for (const auto& item : f.data) {
        Check(item.first == axiom_bench::mixgraph::PrefixModel::Key(rank++), "load key order/coverage");
        Check(item.second.size() == 1 && item.second[0].name == "field0" &&
              item.second[0].value.size() <= 1024, "MixGraph stored field shape");
      }
    }
    Fixture held; fixture = &held; held.hold = true;
    auto p = MixProps(root + "/held.jsonl");
    p.SetProperty("phase.schedule", "M1:40,M1:40"); p.SetProperty("offered.rates", "1000,1000");
    p.SetProperty("runthreadcount", "1"); p.SetProperty("offered.queue_capacity", "4");
    auto future = std::async(std::launch::async, [&] { return RunOfferedEvaluation(p); });
    ReleaseHeld release{held};
    {
      std::unique_lock<std::mutex> lock(held.hold_mutex);
      Check(held.cv.wait_for(lock, std::chrono::seconds(3), [&] { return held.held.load(); }), "no held Get");
    }
    const bool waiting = future.wait_for(std::chrono::milliseconds(130)) == std::future_status::timeout;
    const bool open = held.closes == 0;
    held.release = true; held.cv.notify_all();
    Check(future.get() == 0 && waiting && open, "MixGraph closed with late accepted work"); Lifecycle(held);
    Fixture unheld; fixture = &unheld;
    p.SetProperty("phase.output", root + "/unheld.jsonl");
    Check(RunOfferedEvaluation(p) == 0, "MixGraph rejection replay failed"); Lifecycle(unheld);
    Fixture failed; fixture = &failed; failed.fail_reads = true;
    Check(RunOfferedEvaluation(MixProps(root + "/failed.jsonl")) != 0, "MixGraph swallowed native failure");
    std::cout << "PASS MixGraph shared-driver format, lifecycle, replay, overload, late drain, error propagation\n";
  } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
