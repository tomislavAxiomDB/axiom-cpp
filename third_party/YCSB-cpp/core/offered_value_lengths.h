#ifndef YCSB_C_OFFERED_VALUE_LENGTHS_H_
#define YCSB_C_OFFERED_VALUE_LENGTHS_H_

#include "offered_schedule.h"

namespace ycsbc::offered {
// Synthetic equal-mean distributions. They do not change key, operation or
// arrival RNG state. A length is a pure function of record/request identity.
class ValueLengths {
 public:
  void Init(const utils::Properties& props) {
    name_ = props.GetProperty("offered.value_lengths", "constant");
    mean_ = phases::Integer(props.GetProperty("fieldlength", CoreWorkload::FIELD_LENGTH_DEFAULT), "fieldlength");
    if (mean_ > 1048576) throw utils::Exception("offered value length exceeds1MiB");
    if (name_ == "constant") kind_ = Constant;
    else if (name_ == "uniform-mean120") kind_ = Uniform;
    else if (name_ == "long-tail-mean120") kind_ = LongTail;
    else throw utils::Exception("unknown offered.value_lengths model");
    if (kind_ != Constant && mean_ != 120)
      throw utils::Exception("equal-mean variable models require fieldlength=120");
  }
  bool Variable() const { return kind_ != Constant; }
  const std::string& Name() const { return name_; }
  uint64_t Mean() const { return mean_; }
  uint64_t Min() const { return kind_ == Uniform ? 16 : kind_ == LongTail ? 40 : mean_; }
  uint64_t Max() const { return kind_ == Uniform ? 224 : kind_ == LongTail ? 1032 : mean_; }
  std::vector<uint32_t> TelemetryAlphabet() const {
    if (kind_ == Constant) return {};
    if (kind_ == LongTail) return {40, 72, 136, 264, 520, 1032};
    std::vector<uint32_t> lengths;
    for (uint32_t n = 16; n <= 224; ++n) lengths.push_back(n);
    return lengths;
  }
  static uint64_t LongTailBucket(unsigned bucket) {
    if (bucket >= 64) throw utils::Exception("invalid long-tail probability bucket");
    if (bucket < 32) return 40;
    if (bucket < 48) return 72;
    if (bucket < 56) return 136;
    if (bucket < 60) return 264;
    if (bucket < 62) return 520;
    return 1032;
  }
  uint64_t Draw(uint64_t seed, uint64_t id, bool load) const {
    if (kind_ == Constant) return mean_;
    const uint64_t domain = load ? 61 : 62;
    uint64_t word = Random(seed, id, domain);
    if (kind_ == LongTail) return LongTailBucket(unsigned(word & 63));
    constexpr uint64_t width = 209;
    // Reject the short residue class before modulo reduction. Retry domains
    // are local to this request, never draws from the producer's key stream.
    uint64_t retry = 0;
    while (word < (uint64_t{0} - width) % width)
      word = Random(seed, id, domain + 128 * ++retry);
    return 16 + word % width;
  }
 private:
  enum Kind { Constant, Uniform, LongTail } kind_ = Constant;
  std::string name_ = "constant";
  uint64_t mean_ = 120;
};
}
#endif
