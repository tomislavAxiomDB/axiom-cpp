#include "core/growth_key_model.h"
#include <iostream>
#include <set>
#include <cmath>
using axiom_bench::mixgraph::GrowthKey;
void Check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
int main() {
  try {
    std::array<uint64_t,257> counts{};
    for (uint64_t rank = 0; rank < 100000; ++rank) {
      auto a = GrowthKey::Key(998877, rank);
      auto b = GrowthKey::Key(998877, rank, 1);
      auto c = GrowthKey::Key(998877, rank, UINT64_MAX);
      Check(a == GrowthKey::Key(998877, rank), "nondeterministic key");
      Check(a < b && b < c && c < GrowthKey::Key(998877, rank+1), "coordinate byte order");
      Check(a.size() == GrowthKey::Length(998877, rank), "length mismatch");
      ++counts[a.size()];
    }
    const std::array<unsigned,6> masses{32,16,8,4,2,2};
    for (size_t i=0; i<masses.size(); ++i) {
      double p=double(masses[i])/64;
      Check(std::abs(double(counts[GrowthKey::kLengths[i]])-100000*p) < 7*std::sqrt(100000*p*(1-p)),
            "key distribution");
    }
    std::set<std::string> keys;
    for (uint64_t id=0; id<10000; ++id)
      Check(keys.insert(GrowthKey::Key(42, 99, GrowthKey::InsertSuffix(id))).second, "insert collision");
    Check(!keys.count(GrowthKey::Key(42,99)), "insert collided with initial key");
    bool rejected=false;
    try { GrowthKey::InsertSuffix(UINT64_MAX); } catch (const std::overflow_error&) { rejected=true; }
    Check(rejected, "identity overflow wrapped into initial key");
    Check(GrowthKey::Key(42,UINT64_MAX-1,UINT64_MAX) < GrowthKey::Key(42,UINT64_MAX), "max-rank order");
    std::cout << "PASS growth key identity, order, bounds, distribution, determinism and overflow\n";
  } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
