// Deferred compiled test: private client counters, exact call-duration reuse,
// cross-phase ownership and alphabet/budget validation. No storage workload.
#include "core/phase_metrics.h"
#include <iostream>
#include <sstream>
#include <thread>

using namespace ycsbc;
namespace {
void Check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
class TimedFake : public DB {
 public:
  explicit TimedFake(phases::Metrics& metrics, bool report = true) : m_(metrics), report_(report) {}
  void Init() override {}
  void Cleanup() override {}
  Status Insert(const std::string&, const std::string&, std::vector<Field>& v) override {
    data_ = v; Done(INSERT, 1234); return kOK;
  }
  Status Update(const std::string&, const std::string&, std::vector<Field>& v) override {
    data_ = v; Done(UPDATE, 9876); return kOK;
  }
  Status Read(const std::string&, const std::string&, const std::vector<std::string>*,
              std::vector<Field>& out) override {
    out = data_; Done(READ, 4321); return kOK;
  }
  Status Scan(const std::string&, const std::string&, int,
              const std::vector<std::string>*, std::vector<std::vector<Field>>& out) override {
    out = {data_, data_}; Done(SCAN, 54321); return kOK;
  }
  Status Delete(const std::string&, const std::string&) override { return kNotImplemented; }
 private:
  void Done(Operation op, uint64_t ns) { if (report_) m_.Report(op, ns); }
  phases::Metrics& m_;
  bool report_;
  std::vector<Field> data_;
};
}
int main() {
  try {
    phases::Metrics metrics(3, {16, 224, 1032});
    std::vector<std::unique_ptr<phases::ObservedDB>> clients;
    for (size_t i = 0; i < 8; ++i)
      clients.emplace_back(new phases::ObservedDB(std::make_unique<TimedFake>(metrics), metrics));
    const auto memory_before = metrics.ValueSizes().Bytes();
    Check(memory_before > 0 && memory_before < 2 * 1024 * 1024, "size telemetry memory unexpectedly large");
    std::vector<std::thread> workers;
    for (size_t i = 0; i < clients.size(); ++i) workers.emplace_back([&, i] {
      auto& db = *clients[i];
      for (unsigned n = 0; n < 1000; ++n) {
        phases::Metrics::active_slot = 1 + n % 2;
        std::vector<DB::Field> value{{"field0", std::string(16, 'x')}};
        db.Insert("usertable", "12345678", value);
        std::vector<DB::Field> read;
        db.Read("usertable", "12345678", nullptr, read);
        value[0].value.assign(n % 2 ? 224 : 1032, 'z');
        db.Update("usertable", "12345678", value);
        std::vector<std::vector<DB::Field>> rows;
        db.Scan("usertable", "12345678", 2, nullptr, rows);
      }
    });
    for (auto& worker : workers) worker.join();
    Check(metrics.Valid(), "per-client/call histogram conservation failed");
    Check(metrics.ValueSizes().Bytes() == memory_before, "size telemetry allocated on operation path");
    for (size_t slot : {1u, 2u}) {
      const auto data = metrics.ValueSizes().Merge(slot);
      Check(metrics.ValueSizes().FieldTotals(data, false).first == 12000, "returned field count");
      Check(metrics.ValueSizes().FieldTotals(data, true).first == 8000, "supplied field count");
      Check(metrics.Count(slot, READ, false) == 4000 && metrics.Count(slot, SCAN, false) == 4000,
            "phase attribution changed");
    }
    std::ostringstream live, final;
    metrics.Write(live, "sample", 10, false); metrics.Write(final, "final", 20, true);
    Check(live.str().find("value_sizes") == std::string::npos, "live sample read private counters");
    Check(final.str().find("native_call_payload_latency") != std::string::npos, "missing final size telemetry");
    phases::Metrics::active_slot = 0;
    phases::Metrics missing(1, {16});
    phases::ObservedDB untimed(std::make_unique<TimedFake>(missing, false), missing);
    std::vector<DB::Field> value{{"field0", std::string(16, 'x')}};
    bool rejected = false;
    try { untimed.Insert("usertable", "12345678", value); }
    catch (const std::exception&) { rejected = true; }
    Check(rejected, "observer invented a native-call latency");
    phases::Metrics wrong(1, {16});
    phases::ObservedDB invalid(std::make_unique<TimedFake>(wrong), wrong);
    value[0].value.resize(17);
    rejected = false;
    try { invalid.Insert("usertable", "12345678", value); }
    catch (const std::exception&) { rejected = true; }
    Check(rejected, "out-of-model native field accepted");
    phases::Metrics constant(1);
    Check(!constant.ValueSizes().Enabled(), "constant mode enabled size telemetry");
    std::cout << "PASS size telemetry private counters, bounds, exact duration reuse, final-only merge\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
