// Link to each unchanged native engine. Fresh disposable DB only; clean reopen,
// not crash/durability qualification. No negative lookup may mutate the keyspace.
#include "core/db_factory.h"
#include "core/offered_missing_gets.h"
#include <fstream>
#include <iostream>
#include <memory>

using namespace ycsbc;
namespace {
constexpr unsigned kRecords = 4096;
void Check(bool b, const char* why) { if (!b) throw std::runtime_error(why); }
std::string Key(unsigned n) {
  std::string key(8, '\0');
  for (unsigned i = 0; i < 8; ++i) key[i] = char(uint64_t(n) >> (56 - 8 * i));
  return key;
}
std::vector<DB::Field> Value(unsigned n) {
  std::string value(120, '\0');
  for (size_t i = 0; i < value.size(); ++i) value[i] = char((n * 37 + i * 19) & 255);
  return {{"field0", value}};
}
void Verify(DB& db) {
  for (unsigned n = 0; n < kRecords; ++n) {
    std::vector<DB::Field> absent, present;
    Check(db.Read("usertable", offered::MissingGets::AbsentKey(Key(n)), nullptr, absent) == DB::kNotFound,
          "absent query was not NotFound");
    Check(absent.empty(), "absent query returned payload");
    Check(db.Read("usertable", Key(n), nullptr, present) == DB::kOK, "positive key disappeared");
    const auto expected = Value(n);
    Check(present.size() == 1 && present[0].name == expected[0].name && present[0].value == expected[0].value,
          "positive content changed");
  }
  std::vector<std::vector<DB::Field>> rows;
  Check(db.Scan("usertable", Key(0), kRecords + 1, nullptr, rows) == DB::kOK && rows.size() == kRecords,
        "negative queries changed scanned population");
  for (unsigned n = 0; n < kRecords; ++n) {
    const auto expected = Value(n);
    Check(rows[n].size() == 1 && rows[n][0].name == expected[0].name && rows[n][0].value == expected[0].value,
          "scan content/order changed");
  }
}
}
int main(int argc, char** argv) {
  try {
    Check(argc == 3, "test_missing_native ENGINE PROPERTIES");
    utils::Properties props;
    std::ifstream input(argv[2]); Check(bool(input), "missing native properties"); props.Load(input);
    props.SetProperty("dbname", argv[1]);
    NoneMeasurements metrics;
    auto create = [&] {
      std::unique_ptr<DB> db(DBFactory::CreateDB(&props, &metrics));
      Check(bool(db), "missing native adapter"); db->ValidateConfiguration(); db->Init(); return db;
    };
    auto db = create();
    for (unsigned n = 0; n < kRecords; ++n) {
      auto value = Value(n);
      Check(db->Insert("usertable", Key(n), value) == DB::kOK, "native load failed");
    }
    db->PrepareForRun(); Verify(*db); db->Cleanup(); db.reset();
    props.SetProperty("splinterdb.open_existing", "true"); props.SetProperty("doload", "false");
    db = create(); Verify(*db); db->Cleanup();
    std::cout << "PASS missing native8/9-byte namespace, positive content, scan population and clean reopen\n";
  } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
