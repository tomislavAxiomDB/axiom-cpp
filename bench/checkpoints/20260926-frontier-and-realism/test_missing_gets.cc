// Deferred directed gate; compile only outside measured storage workloads.
#include "core/offered_workload.h"
#include "core/phase_metrics.h"
#include <iostream>
#include <stdexcept>

using namespace ycsbc;
namespace {
void Check(bool b, const char* why) { if (!b) throw std::runtime_error(why); }
utils::Properties Props(const char* percent) {
  utils::Properties p;
  p.SetProperty("offered.missing_get_percent", percent);
  p.SetProperty("keyencoding", "uint64be");
  p.SetProperty("phase.schedule", "C:100");
  return p;
}
}
int main() {
  try {
    struct OldArrival { uint64_t id, due_ns; size_t phase; Operation op; };
    struct OldRequest { OldArrival arrival; uint64_t key, enqueued_ns; int scan_length; };
    static_assert(sizeof(OldArrival) == sizeof(offered::Arrival), "missing flag grew Arrival");
    static_assert(sizeof(OldRequest) == sizeof(offered::Request), "missing flag grew queue slot");
    for (const auto* percent : {"0", "10", "50", "100"}) {
      offered::MissingGets m; m.Init(Props(percent));
      unsigned n = 0;
      for (uint64_t id = 0; id < 10000; ++id) {
        const bool expected = m.Draw(123456, id);
        utils::SeedThreadLocalRandom(id + 987);
        Check(m.Draw(123456, id) == expected, "missing class used worker RNG");
        n += expected;
        auto stored = std::string(8, '\0');
        for (unsigned byte = 0; byte < 8; ++byte) stored[byte] = char(id >> (byte * 8));
        const auto absent = offered::MissingGets::AbsentKey(stored);
        Check(absent.size() == 9 && absent.substr(0, 8) == stored &&
              static_cast<unsigned char>(absent.back()) == 0xa5, "query namespace changed");
      }
      const auto p = std::stoul(percent);
      Check(p ? (p == 100 ? n == 10000 : n > p * 80 && n < p * 120) : n == 0,
            "missing fraction or endpoints changed");
    }
    for (const auto* bad : {"-1", "1", "11", "101", "50x"}) {
      bool rejected = false;
      try { offered::MissingGets m; m.Init(Props(bad)); } catch (const std::exception&) { rejected = true; }
      Check(rejected, "invalid missing percentage accepted");
    }
    for (auto kv : {std::pair{"keyencoding", "string"}, {"phase.schedule", "C:100,M1:100"},
                    {"offered.value_lengths", "uniform-mean120"}}) {
      auto p = Props("10"); p.SetProperty(kv.first, kv.second);
      bool rejected = false;
      try { offered::MissingGets m; m.Init(p); } catch (const std::exception&) { rejected = true; }
      Check(rejected, "unqualified missing combination accepted");
    }
    for (size_t length : {0, 7, 9}) {
      bool rejected = false;
      try { offered::MissingGets::AbsentKey(std::string(length, 'x')); }
      catch (const std::exception&) { rejected = true; }
      Check(rejected, "wrong namespace input accepted");
    }
    Check(!phases::Metrics::expected_read_miss, "initial TLS state");
    {
      phases::ExpectedMissScope outer(true);
      { phases::ExpectedMissScope inner(false); Check(!phases::Metrics::expected_read_miss, "inner TLS"); }
      Check(phases::Metrics::expected_read_miss, "nested TLS restore");
    }
    Check(!phases::Metrics::expected_read_miss, "TLS leaked into next request");
    phases::Metrics metrics(1, {}, true);
    phases::Metrics::active_slot = 0;
    metrics.ReportReadResult(1000, DB::kNotFound);
    Check(metrics.Count(0, READ_FAILED, false) == 1 && !metrics.Valid(), "ordinary missing read accepted");
    phases::Metrics expected(1, {}, true);
    {
      phases::ExpectedMissScope scope(true);
      expected.ReportReadResult(2000, DB::kNotFound);
      Check(expected.MissingCount(0, false) == 1 && !expected.Valid(), "unconfirmed miss accepted");
      ++expected.Current().missing->confirmed;
      expected.Logical(0, READ, true, 3000, 1, 100, true);
      Check(expected.Valid() && expected.MissingCount(0, true) == 1, "confirmed miss rejected");
      expected.ReportReadResult(4000, DB::kError);
      Check(!expected.Valid() && expected.Count(0, READ_FAILED, false) == 1, "native error hidden");
    }
    std::cout << "PASS missing query namespace, replay, bounds, TLS and native outcome accounting\n";
  } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
