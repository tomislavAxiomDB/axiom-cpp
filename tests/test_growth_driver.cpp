#include "core/growth_driver.h"
#include "core/db_factory.h"
#include "utils/utils.h"

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <iostream>
#include <mutex>
#include <unordered_set>

namespace {
using namespace ycsbc;
void Check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
struct Fixture {
  uint64_t first = 0, count = 0;
  std::mutex mutex;
  std::condition_variable cv;
  std::unordered_set<std::string> keys;
  std::atomic<unsigned> active{0}, opens{0}, closes{0};
  std::atomic<bool> cleanup_while_active{false};
  bool delay_first = false, failure = false, exception = false;
  uint64_t delayed_until = 0;
} *fixture = nullptr;
std::string Key(uint64_t number) {
  number = utils::Hash(number);
  std::string key(8, '\0');
  for (unsigned i = 0; i != 8; ++i) key[i] = static_cast<char>(number >> ((7 - i) * 8));
  return key;
}
class Fake : public DB {
 public:
  void Init() override { ++fixture->opens; }
  void Cleanup() override {
    if (fixture->active.load()) fixture->cleanup_while_active.store(true);
    ++fixture->closes;
  }
  Status Insert(const std::string&, const std::string& key, std::vector<Field>& values) override {
    struct Active { Active(){++fixture->active;} ~Active(){--fixture->active;} } active;
    Check(values.size() == 1 && values[0].value.size() == 8, "value codec changed");
    if (fixture->failure || fixture->exception) {
      if (fixture->exception) throw std::runtime_error("injected insert exception");
      return kError;
    }
    std::unique_lock<std::mutex> lock(fixture->mutex);
    if (fixture->delay_first && key == Key(fixture->first)) {
      Check(fixture->cv.wait_for(lock, std::chrono::seconds(10), [] {
        return fixture->keys.size() >= fixture->delayed_until;
      }), "other callers failed to progress beyond old acknowledgement window");
    }
    Check(fixture->keys.insert(key).second, "duplicate key");
    fixture->cv.notify_all();
    return kOK;
  }
  Status Read(const std::string&, const std::string&, const std::vector<std::string>*, std::vector<Field>&) override {
    throw std::runtime_error("growth issued Read");
  }
  Status Update(const std::string&, const std::string&, std::vector<Field>&) override { throw std::runtime_error("growth issued Update"); }
  Status Scan(const std::string&, const std::string&, int, const std::vector<std::string>*, std::vector<std::vector<Field>>&) override {
    throw std::runtime_error("growth issued Scan");
  }
  Status Delete(const std::string&, const std::string&) override { throw std::runtime_error("growth issued Delete"); }
};
DB* NewFake() { return new Fake; }
utils::Properties Props(const std::filesystem::path& output, uint64_t first, uint64_t count) {
  utils::Properties p;
  for (auto pair : {std::pair{"dbname", "growth_fake"}, {"doload", "false"}, {"dotransaction", "true"},
      {"operationcount", "0"}, {"runthreadcount", "4"}, {"loadthreadcount", "2"}, {"fieldcount", "1"},
      {"fieldlength", "8"}, {"field_len_dist", "constant"}, {"insertorder", "hashed"}, {"keyencoding", "uint64be"},
      {"requestdistribution", "uniform"}, {"readproportion", "0"}, {"updateproportion", "0"},
      {"scanproportion", "0"}, {"readmodifywriteproportion", "0"}, {"insertproportion", "1"}, {"status.interval", "1"}})
    p.SetProperty(pair.first, pair.second);
  p.SetProperty("recordcount", std::to_string(first));
  p.SetProperty("growth.records", std::to_string(count));
  p.SetProperty("growth.output", output.string());
  return p;
}
void Success(const std::filesystem::path& output, uint64_t first, uint64_t count, bool delayed) {
  Fixture f; fixture = &f; f.first = first; f.count = count; f.delay_first = delayed; f.delayed_until = 2 * (1u << 16);
  Check(RunGrowthEvaluation(Props(output, first, count)) == 0, "growth failed");
  Check(!f.active.load() && !f.cleanup_while_active.load() && f.opens == 4 && f.closes == 4, "worker/DB ownership failed");
  Check(f.keys.size() == count, "count mismatch");
  for (uint64_t i = 0; i != count; ++i) Check(f.keys.count(Key(first + i)) == 1, "missing appended key");
  Check(!f.keys.count(Key(first - 1)), "growth overwrote old keyspace");
}
}
int main(int argc, char** argv) {
  if (argc != 2) return 2;
  try {
    const std::filesystem::path root(argv[1]);
    Check(root.is_absolute() && std::filesystem::create_directory(root), "fresh absolute root required");
    Check(ycsbc::DBFactory::RegisterDB("growth_fake", NewFake), "register fake");
    Success(root / "delayed.jsonl", UINT64_C(5000000000), 4 * (1u << 16) + 5, true);
    Success(root / "near-limit.jsonl", UINT64_MAX - 101, 100, false);
    for (bool exception : {false, true}) {
      Fixture f; fixture = &f; f.failure = !exception; f.exception = exception;
      Check(ycsbc::RunGrowthEvaluation(Props(root / (exception ? "exception.jsonl" : "failure.jsonl"), 1000, 10000)) == 1,
            "failed insertion accepted");
      Check(!f.active.load() && !f.cleanup_while_active.load() && f.opens == f.closes, "error closed DB with live callers");
    }
    Fixture f; fixture = &f;
    auto invalid = Props(root / "overflow.jsonl", UINT64_MAX - 1, 2);
    Check(ycsbc::RunGrowthEvaluation(invalid) == 1 && f.opens == 0, "overflow mutated database");
    invalid = Props(root / "load.jsonl", 1000, 100);
    invalid.SetProperty("doload", "true");
    Check(ycsbc::RunGrowthEvaluation(invalid) == 1 && f.opens == 0, "growth allowed fresh load");
    invalid = Props(root / "read.jsonl", 1000, 100);
    invalid.SetProperty("readproportion", "0.5");
    Check(ycsbc::RunGrowthEvaluation(invalid) == 1 && f.opens == 0, "growth allowed mixed reads");
    std::cout << "PASS delayed caller beyond window, exact 64-bit append coverage, failure drain and preflight\n";
    return 0;
  } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; return 1; }
}
