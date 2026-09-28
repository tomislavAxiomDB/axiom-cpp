#ifndef YCSB_C_OFFERED_MISSING_GETS_H_
#define YCSB_C_OFFERED_MISSING_GETS_H_

#include "offered_schedule.h"

namespace ycsbc::offered {
// Query-only extension: stored/positive keys remain exactly eight bytes;
// an absent query appends one byte. Width proves disjointness without a
// preliminary Read, extra membership structure, or hash-injectivity assumption.
class MissingGets {
 public:
  void Init(const utils::Properties& props) {
    percent_ = phases::Integer(props.GetProperty("offered.missing_get_percent", "0"),
                               "offered.missing_get_percent");
    if (percent_ != 0 && percent_ != 10 && percent_ != 50 && percent_ != 100)
      throw utils::Exception("missing Get percentage must be0,10,50or100");
    if (!Enabled()) return;
    if (props.GetProperty("keyencoding") != "uint64be" ||
        props.GetProperty("offered.value_lengths", "constant") != "constant")
      throw utils::Exception("missing Get slice requires8-byte keys and constant values");
    for (const auto& phase : phases::ParseSchedule(props.GetProperty("phase.schedule")))
      if (phase.name != "C") throw utils::Exception("initial missing Get slice is read-only C");
  }
  bool Enabled() const { return percent_ != 0; }
  uint64_t Percent() const { return percent_; }
  bool Draw(uint64_t seed, uint64_t id) const {
    if (!percent_) return false;
    if (percent_ == 100) return true;
    // Ten equal classes; reject the short modulo residue. Retries cannot
    // consume any arrival/key/value RNG state or depend on worker scheduling.
    uint64_t word = Random(seed, id, 71), retry = 0;
    while (word < (uint64_t{0} - 10) % 10) word = Random(seed, id, 71 + 128 * ++retry);
    return word % 10 < percent_ / 10;
  }
  static std::string AbsentKey(std::string present_shape) {
    if (present_shape.size() != 8) throw utils::Exception("absent-key input must be8bytes");
    present_shape.push_back(char(0xa5));
    return present_shape;
  }
 private:
  uint64_t percent_ = 0;
};
}  // namespace ycsbc::offered
#endif
