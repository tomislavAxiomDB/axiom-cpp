// Deferred build/test: do not compile or calibrate alongside a measured run.
#include "core/offered_value_lengths.h"
#include "core/offered_workload.h"
#include <array>
#include <iostream>
#include <map>
#include <stdexcept>

namespace {
using ycsbc::offered::ValueLengths;
using ycsbc::utils::Properties;
void Check(bool ok, const char* why) {
  if (!ok) throw std::runtime_error(why);
}
ValueLengths Model(const std::string& name, const std::string& mean = "120") {
  Properties p;
  p.SetProperty("offered.value_lengths", name);
  p.SetProperty("fieldlength", mean);
  ValueLengths result;
  result.Init(p);
  return result;
}
}

int main() {
  try {
    struct OldRequest { ycsbc::offered::Arrival arrival; uint64_t key, enqueued_ns; int scan_length; };
    static_assert(sizeof(OldRequest) == sizeof(ycsbc::offered::Request), "request queue grew unexpectedly");
    uint64_t sum = 0;
    std::map<uint64_t, unsigned> frequencies;
    for (unsigned bucket = 0; bucket < 64; ++bucket) {
      const auto length = ValueLengths::LongTailBucket(bucket);
      sum += length;
      ++frequencies[length];
    }
    Check(sum == 64 * 120, "long-tail expected mean changed");
    const std::map<uint64_t, unsigned> expected{{40,32},{72,16},{136,8},{264,4},{520,2},{1032,2}};
    Check(frequencies == expected, "long-tail probability mass changed");
    for (const auto* name : {"constant", "uniform-mean120", "long-tail-mean120"}) {
      const auto model = Model(name);
      uint64_t total = 0;
      std::array<uint64_t, 8192> replay{};
      for (size_t id = 0; id < replay.size(); ++id) {
        replay[id] = model.Draw(2026092601, id, true);
        Check(replay[id] >= model.Min() && replay[id] <= model.Max(), "load length out of bounds");
        const auto changed = model.Draw(2026092601, id, false);
        Check(changed >= model.Min() && changed <= model.Max(), "update length out of bounds");
        total += replay[id];
      }
      for (size_t id = replay.size(); id--;) {
        ycsbc::utils::SeedThreadLocalRandom(id + 999);
        Check(model.Draw(2026092601, id, true) == replay[id], "length depends on worker RNG/order");
      }
      std::cout << name << " sampled_mean=" << double(total) / replay.size() << '\n';
    }
    Check(Model("constant", "100").Draw(1, 2, false) == 100, "constant profile changed");
    Properties defaults;
    ValueLengths default_model;
    default_model.Init(defaults);
    Check(default_model.Mean() == 100, "CoreWorkload default field length changed");
    for (const auto& bad : {std::pair{"unknown", "120"}, {"uniform-mean120", "121"},
                            {"long-tail-mean120", "0"}, {"constant", "1048577"},
                            {"constant", "-1"}, {"constant", "120x"}}) {
      bool rejected = false;
      try { (void)Model(bad.first, bad.second); }
      catch (const std::exception&) { rejected = true; }
      Check(rejected, "malformed length profile accepted");
    }
    std::cout << "PASS equal-mean value models, bounds, replay and malformed profiles\n";
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
