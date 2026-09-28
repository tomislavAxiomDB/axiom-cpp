// Shared benchmark model only, not engine code. See MIXGRAPH.md for provenance
// and explicit adaptations. Native qualification is required before measurement.
#ifndef AXIOM_BENCH_MIXGRAPH_MODEL_H
#define AXIOM_BENCH_MIXGRAPH_MODEL_H
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <random>
#include <stdexcept>
#include <string>

namespace axiom_bench::mixgraph {
enum class Op { Get, Put, Seek };
struct Shape {
  Op op;
  uint64_t key;
  uint32_t field_bytes = 0, reference_scan_rows = 0, scan_rows = 0;
  unsigned range = 0;
};
class PrefixModel {
 public:
  struct Range { uint64_t begin = 0, weight = 0; };
  explicit PrefixModel(uint64_t records) : records_(records), range_size_(records / 30) {
    if (records < 1000 || records > 5000000000ULL)
      throw std::invalid_argument("MixGraph model population must be1000..5B");
    uint64_t scale = 0;
    for (unsigned i = 0; i < ranges_.size(); ++i) {
      const unsigned rank = 30 - i;
      const double p = 14.18 * std::exp(-2.917 * rank) + .0164 * std::exp(-.08082 * rank);
      if (!scale) scale = uint64_t(std::floor(1.0 / p)) + 1;
      ranges_[i].weight = uint64_t(std::floor(scale * p));
      weight_sum_ += ranges_[i].weight;
    }
    std::mt19937_64 shuffle(weight_sum_);
    for (unsigned i = 0; i < ranges_.size(); ++i)
      std::swap(ranges_[i], ranges_[shuffle() % ranges_.size()]);
    uint64_t offset = 0;
    for (auto& range : ranges_) { range.begin = offset; offset += range.weight; }
    if (!weight_sum_ || offset != weight_sum_) throw std::logic_error("invalid range mass");
    load_bits_ = 64 - __builtin_clzll(records_ - 1);
    load_mask_ = (uint64_t{1} << load_bits_) - 1;
  }
  Shape Draw(uint64_t input) const {
    if (input >= records_) throw std::invalid_argument("MixGraph input rank outside population");
    const unsigned bucket = input % 1000;
    Shape result{bucket < 830 ? Op::Get : bucket < 970 ? Op::Put : Op::Seek, 0};
    const auto point = input % weight_sum_;
    const auto it = std::upper_bound(ranges_.begin(), ranges_.end(), point,
        [](uint64_t value, const Range& range) { return value < range.begin; });
    result.range = unsigned(it - ranges_.begin() - 1);
    const double key_u = double(input % range_size_) / range_size_;
    const uint64_t key_seed = CheckedCeil(std::pow(key_u / .002312, 1.0 / .3467));
    std::mt19937_64 keys(key_seed);
    result.key = range_size_ * result.range + keys() % range_size_;
    const double u = double(input) / records_;
    if (result.op == Op::Put) {
      uint64_t bytes = Pareto(u, .2615, 25.45);
      if (bytes < 10) bytes = 10;
      else if (bytes > 1024) bytes %= 1024;
      result.field_bytes = uint32_t(bytes);
    } else if (result.op == Op::Seek) {
      result.reference_scan_rows = uint32_t(Pareto(u, 2.517, 14.236) % 10000);
      result.scan_rows = std::max(1u, result.reference_scan_rows); // explicit common-Seek correction
    }
    return result;
  }
  // Bijection on the next power-of-two domain, cycle-walked back into[0,N).
  // Fresh loads include each rank once without an O(N) shuffle table. This is
  // a deterministic scrambled permutation, NOT db_bench fillrandom/replacement.
  uint64_t LoadRank(uint64_t ordinal, uint64_t seed) const {
    if (ordinal >= records_) throw std::invalid_argument("load ordinal outside population");
    uint64_t x = ordinal;
    const unsigned shift = std::max(1u, load_bits_ / 3);
    do {
      x ^= seed & load_mask_;
      x ^= x >> shift;
      x = (x * 0xbf58476d1ce4e5b9ULL) & load_mask_;
      x ^= x >> shift;
      x = (x * 0x94d049bb133111ebULL) & load_mask_;
      x ^= x >> shift;
    } while (x >= records_);
    return x;
  }
  static std::string Key(uint64_t rank) {
    std::string result(48, '0');
    for (unsigned i = 0; i < 8; ++i) result[i] = char(rank >> (56 - 8*i));
    return result;
  }
  const std::array<Range, 30>& Ranges() const { return ranges_; }
  uint64_t WeightSum() const { return weight_sum_; }
  uint64_t QueriedRanks() const { return range_size_ * 30; }
 private:
  static uint64_t CheckedCeil(double n) {
    if (!std::isfinite(n) || n < 0 || n >= double(INT64_MAX))
      throw std::invalid_argument("MixGraph numeric domain overflow");
    return uint64_t(std::ceil(n));
  }
  static uint64_t Pareto(double survival, double shape, double scale) {
    if (!(survival > 0 && survival < 1)) throw std::invalid_argument("MixGraph Pareto endpoint");
    return CheckedCeil(scale * (std::pow(survival, -shape) - 1.0) / shape);
  }
  uint64_t records_, range_size_, weight_sum_ = 0, load_mask_ = 0;
  unsigned load_bits_ = 0;
  std::array<Range, 30> ranges_{};
};
}  // namespace axiom_bench::mixgraph
#endif
