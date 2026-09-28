#ifndef YCSB_C_OFFERED_MIXGRAPH_H_
#define YCSB_C_OFFERED_MIXGRAPH_H_
#include "mixgraph_model.h"
#include <ostream>
#include <vector>

namespace ycsbc::offered {
// Producer-owned distribution/accounting counters. Read only after producer
// and all clients join. No per-request allocation or per-scan-row work here.
class MixGraphTelemetry {
 public:
  struct Counts {
    uint64_t offered = 0, accepted = 0, rejected = 0;
    void Record(bool admitted) { ++offered; ++(admitted ? accepted : rejected); }
  };
  struct Slot {
    std::array<std::array<Counts, 3>, 30> ranges{};
    std::array<uint64_t, 1033> offered_values{}, accepted_values{};
    std::array<uint64_t, 10000> offered_scans{}, accepted_scans{};
    std::array<Counts, 30> insert_ranges{};
    std::array<uint64_t, 257> offered_keys{}, accepted_keys{};
    uint64_t corrected_zero_scans = 0, accepted_corrected_zero_scans = 0;
  };
  explicit MixGraphTelemetry(size_t phases, bool growth = false) : slots_(phases), growth_(growth) {}
  size_t Bytes() const { return sizeof(*this) + slots_.capacity() * sizeof(Slot); }
  void Record(size_t phase, const axiom_bench::mixgraph::Shape& shape, bool admitted,
              bool new_insert = false, unsigned key_bytes = 48) {
    auto& s = slots_.at(phase);
    if (new_insert) {
      if (!growth_ || shape.op != axiom_bench::mixgraph::Op::Put)
        throw std::logic_error("unexpected new insert in reference MixGraph");
      s.insert_ranges.at(shape.range).Record(admitted);
    } else s.ranges.at(shape.range).at(static_cast<unsigned>(shape.op)).Record(admitted);
    if (growth_) {
      ++s.offered_keys.at(key_bytes);
      if (admitted) ++s.accepted_keys.at(key_bytes);
    }
    if (shape.op == axiom_bench::mixgraph::Op::Put) {
      ++s.offered_values.at(shape.field_bytes);
      if (admitted) ++s.accepted_values.at(shape.field_bytes);
    } else if (shape.op == axiom_bench::mixgraph::Op::Seek) {
      ++s.offered_scans.at(shape.scan_rows);
      if (admitted) ++s.accepted_scans.at(shape.scan_rows);
      if (!shape.reference_scan_rows) {
        ++s.corrected_zero_scans;
        if (admitted) ++s.accepted_corrected_zero_scans;
      }
    }
  }
  void Write(std::ostream& out) const {
    out << "{\"event\":\"mixgraph_final\",\"slots\":[";
    for (size_t i = 0; i < slots_.size(); ++i) {
      if (i) out << ',';
      const auto& s = slots_[i];
      out << "{\"slot\":" << i + 1 << ",\"ranges\":[";
      for (size_t range = 0; range < 30; ++range) {
        if (range) out << ',';
        out << "{\"range\":" << range << ",\"ops\":{";
        for (size_t op = 0; op < 3; ++op) {
          if (op) out << ',';
          const auto& c = s.ranges[range][op];
          out << '"' << std::array<const char*, 3>{"READ", "UPDATE", "SCAN"}[op]
              << "\":{\"offered\":" << c.offered << ",\"accepted\":" << c.accepted
              << ",\"rejected\":" << c.rejected << '}';
        }
        if (growth_) {
          const auto& c = s.insert_ranges[range];
          out << ",\"INSERT\":{\"offered\":" << c.offered << ",\"accepted\":" << c.accepted
              << ",\"rejected\":" << c.rejected << '}';
        }
        out << "}}";
      }
      out << ']';
      auto histogram = [&](const char* name, const auto& bins) {
        out << ",\"" << name << "\":{";
        bool first = true;
        for (size_t n = 0; n < bins.size(); ++n) if (bins[n]) {
          if (!first) out << ',';
          first = false; out << '"' << n << "\":" << bins[n];
        }
        out << '}';
      };
      histogram("offered_value_lengths", s.offered_values);
      histogram("accepted_value_lengths", s.accepted_values);
      histogram("offered_scan_lengths", s.offered_scans);
      histogram("accepted_scan_lengths", s.accepted_scans);
      if (growth_) {
        histogram("offered_key_lengths", s.offered_keys);
        histogram("accepted_key_lengths", s.accepted_keys);
      }
      out << ",\"corrected_zero_scans\":" << s.corrected_zero_scans
          << ",\"accepted_corrected_zero_scans\":" << s.accepted_corrected_zero_scans << '}';
    }
    out << "]}\n";
  }
 private:
  std::vector<Slot> slots_;
  bool growth_ = false;
};
}  // namespace ycsbc::offered
#endif
