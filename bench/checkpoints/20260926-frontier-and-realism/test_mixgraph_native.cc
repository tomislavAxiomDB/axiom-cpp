// Exact same native content gate for all three unchanged engine libraries.
#include "core/db_factory.h"
#include "core/mixgraph_model.h"
#include <array>
#include <fstream>
#include <iostream>
#include <memory>
using namespace ycsbc;
namespace {
constexpr unsigned kRecords = 4096;
void Check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
std::string Key(unsigned n) { return axiom_bench::mixgraph::PrefixModel::Key(n); }
std::vector<DB::Field> Value(unsigned n, unsigned generation) {
  constexpr std::array<unsigned, 7> lengths = {0, 1, 10, 43, 127, 511, 1024};
  const auto length = generation ? lengths[(n + generation) % lengths.size()] : 43;
  std::string value(length, '\0');
  for (size_t i = 0; i < length; ++i) value[i] = char((n*37 + i*19 + generation*71) & 255);
  return {{"field0", std::move(value)}};
}
void Equal(const std::vector<DB::Field>& a, const std::vector<DB::Field>& b) {
  Check(a.size() == 1 && a[0].name == b[0].name && a[0].value == b[0].value,
        "MixGraph native value/content/length mismatch");
}
void Verify(DB& db, unsigned generation) {
  for (unsigned n = 0; n < kRecords; ++n) {
    std::vector<DB::Field> out;
    Check(db.Read("usertable", Key(n), nullptr, out) == DB::kOK, "MixGraph native Get failed");
    Equal(out, Value(n, generation));
  }
  for (unsigned start : {0u, 17u, 997u, kRecords - 7, kRecords})
    for (unsigned length : {1u, 3u, 100u, 9999u}) {
      std::vector<std::vector<DB::Field>> rows;
      Check(db.Scan("usertable", Key(start), int(length), nullptr, rows) == DB::kOK, "MixGraph native Scan failed");
      Check(rows.size() == std::min(length, kRecords-start), "MixGraph scan length/EOF mismatch");
      for (size_t i = 0; i < rows.size(); ++i) Equal(rows[i], Value(start + unsigned(i), generation));
    }
}
}
int main(int argc, char** argv) {
  try {
    Check(argc == 3, "test_mixgraph_native ENGINE PROPERTIES");
    utils::Properties p; std::ifstream input(argv[2]); Check(bool(input), "native properties unavailable");
    p.Load(input); p.SetProperty("dbname", argv[1]); NoneMeasurements measurements;
    auto create = [&] {
      std::unique_ptr<DB> db(DBFactory::CreateDB(&p, &measurements));
      Check(bool(db), "native adapter missing"); db->ValidateConfiguration(); db->Init(); return db;
    };
    auto db = create(); axiom_bench::mixgraph::PrefixModel model(kRecords);
    for (unsigned ordinal = 0; ordinal < kRecords; ++ordinal) {
      const auto n = unsigned(model.LoadRank(ordinal, 2026092601)); auto v = Value(n, 0);
      Check(db->Insert("usertable", Key(n), v) == DB::kOK, "MixGraph native insert failed");
    }
    db->PrepareForRun(); Verify(*db, 0);
    for (unsigned generation = 1; generation <= 7; ++generation) {
      for (unsigned n = 0; n < kRecords; ++n) {
        auto v = Value(n, generation);
        Check(db->Update("usertable", Key(n), v) == DB::kOK, "MixGraph grow/shrink Update failed");
      }
      Verify(*db, generation); db->Cleanup(); db.reset();
      p.SetProperty("splinterdb.open_existing", "true"); p.SetProperty("doload", "false");
      db = create(); Verify(*db, generation);
    }
    db->Cleanup();
    std::cout << "PASS MixGraph native48-byte ordered keys,0..1024-byte fields, grow/shrink, scans1..9999, EOF, seven clean reopens\n";
  } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
