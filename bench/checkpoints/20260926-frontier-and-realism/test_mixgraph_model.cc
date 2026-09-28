// Deferred standalone fidelity gate, not an engine or performance benchmark.
#include "core/mixgraph_model.h"
#include <chrono>
#include <iostream>
#include <numeric>
#include <set>
#include <vector>

using namespace axiom_bench::mixgraph;
namespace {
void Check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
// Independent, direct reference formulas and linear interval lookup. Keep this
// separate from PrefixModel so later generator optimizations retain a reference.
Shape Reference(uint64_t n, uint64_t input) {
  std::vector<uint64_t> weights;
  const auto probability = [](int rank) { return 14.18 * std::exp(-2.917 * rank) +
                                               .0164 * std::exp(-.08082 * rank); };
  const uint64_t scale = uint64_t(std::floor(1 / probability(30))) + 1;
  for (int rank = 30; rank; --rank) weights.push_back(uint64_t(std::floor(scale * probability(rank))));
  const auto total = std::accumulate(weights.begin(), weights.end(), uint64_t{0});
  std::mt19937_64 permutation(total);
  for (size_t i = 0; i < weights.size(); ++i) std::swap(weights[i], weights[permutation() % 30]);
  auto cursor = input % total;
  unsigned range = 0;
  while (cursor >= weights[range]) cursor -= weights[range++];
  const auto size = n / 30;
  const double offset_u = double(input % size) / size;
  std::mt19937_64 key(uint64_t(std::ceil(std::pow(offset_u / .002312, 1 / .3467))));
  Shape r{input % 1000 < 830 ? Op::Get : input % 1000 < 970 ? Op::Put : Op::Seek,
          size * range + key() % size};
  r.range = range;
  const double u = double(input) / n;
  if (r.op == Op::Put) {
    auto bytes = uint64_t(std::ceil(25.45 * (std::pow(u, -.2615) - 1) / .2615));
    if (bytes < 10) bytes = 10;
    else if (bytes > 1024) bytes %= 1024;
    r.field_bytes = uint32_t(bytes);
  } else if (r.op == Op::Seek) {
    r.reference_scan_rows = uint32_t(uint64_t(std::ceil(14.236 * (std::pow(u, -2.517) - 1) / 2.517)) % 10000);
    r.scan_rows = std::max(1u, r.reference_scan_rows);
  }
  return r;
}
void Equal(const Shape& a, const Shape& b) {
  Check(a.op == b.op && a.key == b.key && a.range == b.range && a.field_bytes == b.field_bytes &&
        a.reference_scan_rows == b.reference_scan_rows && a.scan_rows == b.scan_rows,
        "MixGraph reference disagreement");
}
}
int main() {
  try {
    std::mt19937_64 rng(2026092601);
    for (uint64_t n : {1000ULL, 4096ULL, 10000000ULL, 50000000ULL, 5000000000ULL}) {
      PrefixModel model(n);
      Check(model.QueriedRanks() <= n && n - model.QueriedRanks() < 30, "range tail bounds");
      for (uint64_t input : {0ULL, 829ULL, 830ULL, 969ULL, 970ULL, 999ULL})
        Equal(model.Draw(input), Reference(n, input));
      Equal(model.Draw(n - 1), Reference(n, n - 1));
      for (unsigned sample = 0; sample < 3000; ++sample) {
        const auto input = rng() % n;
        const auto shape = model.Draw(input);
        Equal(shape, Reference(n, input));
        Check(shape.key < model.QueriedRanks() && shape.range == shape.key / (n / 30), "key escaped range");
        Check(shape.field_bytes <= 1024 && shape.scan_rows < 10000, "length escaped reference bounds");
        const auto rank = model.LoadRank(input, 98765);
        Check(rank < n && rank == model.LoadRank(input, 98765), "load permutation bounds/replay");
      }
    }
    for (uint64_t n : {1000ULL, 4096ULL, 5000ULL, 8193ULL}) {
      PrefixModel model(n);
      std::set<uint64_t> seen;
      for (uint64_t ordinal = 0; ordinal < n; ++ordinal) seen.insert(model.LoadRank(ordinal, 1234));
      Check(seen.size() == n && *seen.begin() == 0 && *seen.rbegin() == n-1,
            "fresh shuffled load does not cover every key exactly once");
    }
    for (uint64_t rank : {0ULL, 255ULL, 256ULL, 5000000000ULL}) {
      const auto key = PrefixModel::Key(rank);
      Check(key.size() == 48 && key.substr(8) == std::string(40, '0'), "key shape changed");
      uint64_t decoded = 0;
      for (unsigned i = 0; i < 8; ++i) decoded = (decoded << 8) | static_cast<unsigned char>(key[i]);
      Check(decoded == rank && key < PrefixModel::Key(rank + 1), "key ordering/hash changed");
    }
    for (uint64_t n : {0ULL, 999ULL, 5000000001ULL}) {
      bool rejected = false;
      try { PrefixModel model(n); } catch (const std::invalid_argument&) { rejected = true; }
      Check(rejected, "unsupported model population accepted");
    }
    bool rejected = false;
    try { PrefixModel(1000).Draw(1000); } catch (const std::invalid_argument&) { rejected = true; }
    Check(rejected, "invalid input rank accepted");
    // Small fake-DB gates cannot afford a5B load. Separately qualify the full
    // population's actual model computation, with the same750k/s headroom
    // requirement as the integrated producer (maximum offered demand500k/s).
    PrefixModel full(5000000000ULL);
    uint64_t checksum = 0;
    constexpr unsigned draws = 1000000;
    const auto began = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < draws; ++i) {
      const auto shape = full.Draw(rng() % 5000000000ULL);
      checksum += shape.key + shape.field_bytes + shape.scan_rows;
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    std::cout << "MixGraph5B model draws/s=" << draws / seconds << " checksum=" << checksum << '\n';
    Check(draws / seconds >= 750000, "5B model underfeeds required generator headroom");
    std::cout << "PASS MixGraph reference mapping, bounds, key order, load bijection and replay\n";
  } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
