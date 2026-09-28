// Deferred: link the SAME test to each frozen engine adapter/library, outside
// measured runs. Fresh disposable paths only; validates normal clean reopen,
// NOT crashes, power failures, transaction atomicity, or durable acknowledgments.
#include "core/db_factory.h"
#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <memory>

using namespace ycsbc;
namespace {
constexpr unsigned kRecords = 4096;
void Check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
std::string Key(unsigned n) {
  std::string key(8, '\0');
  for (unsigned i = 0; i < 8; ++i) key[i] = char(uint64_t(n) >> (56 - i * 8));
  return key;
}
std::vector<DB::Field> Value(unsigned n, unsigned generation) {
  constexpr std::array<size_t, 6> sizes = {16, 224, 40, 1032, 72, 520};
  const auto length = sizes[(n + generation) % sizes.size()];
  std::string value(length, '\0');
  for (size_t i = 0; i < length; ++i) value[i] = char((n * 37 + i * 19 + generation * 71) & 255);
  return {{"field0", std::move(value)}};
}
void Equal(const std::vector<DB::Field>& actual, const std::vector<DB::Field>& expected) {
  Check(actual.size() == 1 && actual[0].name == expected[0].name && actual[0].value == expected[0].value,
        "variable native field/content/length mismatch");
}
void Verify(DB& db, unsigned generation) {
  for (unsigned n = 0; n < kRecords; ++n) {
    std::vector<DB::Field> out;
    Check(db.Read("usertable", Key(n), nullptr, out) == DB::kOK, "variable native Get failed");
    Equal(out, Value(n, generation));
  }
  for (unsigned start : {0u, 17u, 997u, kRecords - 7, kRecords}) {
    std::vector<std::vector<DB::Field>> rows;
    Check(db.Scan("usertable", Key(start), 100, nullptr, rows) == DB::kOK, "variable native Scan failed");
    Check(rows.size() == std::min(100u, kRecords - start), "variable scan length/EOF mismatch");
    for (size_t i = 0; i < rows.size(); ++i) Equal(rows[i], Value(start + unsigned(i), generation));
  }
}
}
int main(int argc, char** argv) {
  try {
    Check(argc == 3, "test_variable_native ENGINE PROPERTIES");
    utils::Properties props;
    std::ifstream input(argv[2]); Check(bool(input), "cannot open native properties"); props.Load(input);
    props.SetProperty("dbname", argv[1]);
    NoneMeasurements metrics;
    auto create = [&] {
      std::unique_ptr<DB> db(DBFactory::CreateDB(&props, &metrics));
      Check(bool(db), "variable native adapter missing");
      db->ValidateConfiguration(); db->Init(); return db;
    };
    auto db = create();
    for (unsigned n = 0; n < kRecords; ++n) {
      auto v = Value(n, 0);
      Check(db->Insert("usertable", Key(n), v) == DB::kOK, "variable native insert failed");
    }
    db->PrepareForRun(); Verify(*db, 0);
    // Every key traverses both large->small and small->large transitions;
    // an update remains one Update, with no artificial extra Read in the binding.
    for (unsigned generation = 1; generation <= 6; ++generation) {
      for (unsigned n = 0; n < kRecords; ++n) {
        auto value = Value(n, generation);
        if (generation % 2) {
          std::vector<DB::Field> old;
          Check(db->Read("usertable", Key(n), nullptr, old) == DB::kOK, "client RMW Get failed");
          Equal(old, Value(n, generation - 1));
        }
        Check(db->Update("usertable", Key(n), value) == DB::kOK, "variable grow/shrink update failed");
      }
      Verify(*db, generation);
      db->Cleanup(); db.reset();
      props.SetProperty("splinterdb.open_existing", "true"); props.SetProperty("doload", "false");
      db = create(); Verify(*db, generation);
    }
    db->Cleanup();
    std::cout << "PASS variable native16..1032-byte binary values, growth/shrink, client RMW, ordered scans, EOF, six clean reopens\n";
  } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
