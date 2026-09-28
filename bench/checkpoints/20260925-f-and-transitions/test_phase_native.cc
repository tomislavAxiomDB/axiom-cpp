// The same content/lifecycle check is linked to each qualified native adapter.
#include "core/db_factory.h"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <memory>

using namespace ycsbc;
namespace {
void Check(bool ok, const char *msg) { if (!ok) throw std::runtime_error(msg); }
std::string Key(unsigned n) {
  std::string k(8, '\0');
  for (unsigned i = 0; i < 8; ++i) k[i] = char(uint64_t(n) >> (56 - i * 8));
  return k;
}
std::vector<DB::Field> Value(unsigned n, bool changed) {
  return {{"field0", std::string(changed ? 130 : 120, char('a' + n % 20))}};
}
void Verify(DB &db, bool changed) {
  for (unsigned n = 0; n < 64; ++n) {
    std::vector<DB::Field> out;
    Check(db.Read("usertable", Key(n), nullptr, out) == DB::kOK, "native Get failed");
    const auto expected = Value(n, changed && n % 3 == 0);
    Check(out.size() == 1 && out[0].name == expected[0].name && out[0].value == expected[0].value,
          "native Get value mismatch");
  }
  for (unsigned start : {0u, 17u, 60u}) {
    std::vector<std::vector<DB::Field>> out;
    Check(db.Scan("usertable", Key(start), 10, nullptr, out) == DB::kOK, "native Scan failed");
    Check(out.size() == std::min(10u, 64 - start), "native Scan row count mismatch");
    for (size_t i = 0; i < out.size(); ++i) {
      const unsigned n = start + i;
      const auto expected = Value(n, changed && n % 3 == 0);
      Check(out[i].size() == 1 && out[i][0].name == expected[0].name &&
            out[i][0].value == expected[0].value, "native Scan order/value mismatch");
    }
  }
}
}

int main(int argc, char **argv) {
  try {
    Check(argc == 3, "usage: test_phase_native DB PROPERTIES");
    utils::Properties p;
    std::ifstream f(argv[2]);
    p.Load(f);
    p.SetProperty("dbname", argv[1]);
    NoneMeasurements metrics;
    auto create = [&] {
      std::unique_ptr<DB> d(DBFactory::CreateDB(&p, &metrics));
      Check(bool(d), "native adapter missing");
      d->ValidateConfiguration(); d->Init(); return d;
    };
    auto db = create();
    for (unsigned n = 0; n < 64; ++n) {
      auto v = Value(n, false);
      Check(db->Insert("usertable", Key(n), v) == DB::kOK, "native Insert failed");
    }
    db->PrepareForRun();
    Verify(*db, false);
    for (unsigned n = 0; n < 64; n += 3) {
      auto v = Value(n, true);
      Check(db->Update("usertable", Key(n), v) == DB::kOK, "native Update failed");
    }
    Verify(*db, true);
    db->Cleanup(); db.reset();
    p.SetProperty("splinterdb.open_existing", "true");
    p.SetProperty("doload", "false");
    db = create();
    Verify(*db, true);
    db->Cleanup();
    std::cout << "PASS native values, overwrites, scans, EOF, preparation and clean reopen\n";
    return 0;
  } catch (const std::exception &e) { std::cerr << e.what() << '\n'; return 1; }
}
