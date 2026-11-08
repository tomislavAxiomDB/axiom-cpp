#ifndef YCSB_C_PHASE_SCHEDULE_H_
#define YCSB_C_PHASE_SCHEDULE_H_

#include "core_workload.h"
#include "zipfian_generator.h"
#include <array>
#include <charconv>
#include <limits>
#include <memory>

namespace ycsbc::phases {
struct Phase {
  std::string name;
  uint64_t begin_us = 0;
  uint64_t end_us = 0;
  // INSERT, READ, UPDATE, SCAN, client RMW. Integer percentage boundaries.
  std::array<unsigned, 5> weights{};
  Operation Select(double draw) const {
    double cumulative = 0;
    for (size_t i = 0; i < weights.size(); ++i) {
      cumulative += weights[i];
      if (draw * 100.0 < cumulative) return static_cast<Operation>(i);
    }
    throw utils::Exception("invalid phase selection draw");
  }
};

inline uint64_t Integer(const std::string &s, const char *name) {
  uint64_t n = 0;
  auto r = std::from_chars(s.data(), s.data() + s.size(), n);
  if (s.empty() || r.ec != std::errc{} || r.ptr != s.data() + s.size())
    throw utils::Exception(std::string("invalid ") + name + "=" + s);
  return n;
}

inline std::vector<Phase> ParseSchedule(const std::string &s) {
  std::vector<Phase> result;
  uint64_t end = 0;
  size_t start = 0;
  do {
    const size_t comma = s.find(',', start);
    const auto token = s.substr(start, comma - start);
    const size_t colon = token.find(':');
    if (colon == std::string::npos)
      throw utils::Exception("phase.schedule expects NAME:milliseconds,...");
    Phase p;
    p.name = token.substr(0, colon);
    if (p.name == "C") p.weights = {0, 100, 0, 0, 0};
    else if (p.name == "A") p.weights = {0, 50, 50, 0, 0};
    // Mixed traffic over an existing fixed keyspace: no insertion horizon or
    // capacity growth. RMW is the existing client read followed by update.
    else if (p.name == "M0") p.weights = {0, 50, 30, 10, 10};
    else if (p.name == "E") p.weights = {5, 0, 0, 95, 0};
    else if (p.name == "M1") p.weights = {10, 50, 20, 10, 10};
    else throw utils::Exception("unknown phase " + p.name);
    const uint64_t ms = Integer(token.substr(colon + 1), "phase duration");
    if (!ms || ms > 86400000 || result.size() >= 8)
      throw utils::Exception("phase bounds: 1..86400000ms, at most 8 phases");
    p.begin_us = end;
    end += ms * 1000;
    p.end_us = end;
    result.push_back(p);
    if (comma == std::string::npos) break;
    start = comma + 1;
  } while (true);
  return result;
}

inline size_t PhaseAt(const std::vector<Phase> &schedule, uint64_t elapsed_us) {
  size_t i = 0;
  while (i < schedule.size() && elapsed_us >= schedule[i].end_us) ++i;
  return i;
}

// Exactly one instance spans the load and every workload phase. In particular,
// neither the insert sequence nor the acknowledged frontier resets at a change
// of operation mix. The bound includes all new inserts across the whole run.
class Workload : public CoreWorkload {
 public:
  void InitBounded(const utils::Properties &p, uint64_t budget) {
    auto core = p;
    const auto locality = p.GetProperty("phase.locality", "fixed");
    if (locality != "fixed" && locality != "zipfian-mirror")
      throw utils::Exception("unknown phase.locality");
    if (locality == "zipfian-mirror") {
      const auto schedule = ParseSchedule(p.GetProperty("phase.schedule"));
      for (const auto &phase : schedule)
        if (phase.name != "C") throw utils::Exception("zipfian-mirror requires read-only C phases");
      const auto directions = p.GetProperty("phase.locality.directions");
      size_t start = 0;
      do {
        const auto comma = directions.find(',', start);
        const auto direction = directions.substr(start, comma - start);
        if (direction != "forward" && direction != "reverse")
          throw utils::Exception("invalid phase.locality.directions");
        reverse_.push_back(direction == "reverse");
        if (comma == std::string::npos) break;
        start = comma + 1;
      } while (true);
      if (reverse_.size() != schedule.size())
        throw utils::Exception("one locality direction required per phase");
      size_t used = 0;
      const auto value = p.GetProperty("phase.locality.theta", "0.8");
      const double theta = std::stod(value, &used);
      if (used != value.size() || !std::isfinite(theta) || theta <= 0 || theta >= 1)
        throw utils::Exception("locality theta must be finite and in (0,1)");
      const auto records = Integer(p.GetProperty("recordcount"), "recordcount");
      if (records < 2 || records >= ZipfianGenerator::kMaxNumItems || budget != 0)
        throw utils::Exception("zipfian-mirror needs fixed loaded keyspace and zero insertion budget");
      // Use the existing YCSB rank generator, including its exact one-time
      // normalization sum. No O(N) table, no per-phase reinitialization, and no
      // logical IDs outside the successful fresh load. Normalization time is
      // separately reported by the driver, not hidden in workload throughput.
      locality_.reset(new ZipfianGenerator(0, records - 1, theta));
      core.SetProperty("requestdistribution", "uniform");
      core.SetProperty("requestdistribution.expectednewkeys", "0");
    } else if (p.ContainsKey("phase.locality.directions") || p.ContainsKey("phase.locality.theta")) {
      throw utils::Exception("locality options require phase.locality=zipfian-mirror");
    }
    CoreWorkload::Init(core);
    insert_limit_ = record_count_ + budget;
  }
  static uint64_t Mirror(uint64_t rank, uint64_t records, bool reverse) {
    if (rank >= records) throw utils::Exception("locality rank outside loaded keyspace");
    return reverse ? records - 1 - rank : rank;
  }
  DB::Status Execute(DB &db, Operation op, size_t phase = 0) {
    if (locality_) {
      if (op != READ) throw utils::Exception("non-read in moving-locality workload");
      // Admission's phase stays attached to this request across boundaries.
      // Shared generator parameters and directions are immutable. BuildKeyName
      // retains the common hashed/uint64be encoding used during load.
      const auto key = BuildKeyName(Mirror(locality_->Next(), record_count_, reverse_.at(phase)));
      std::vector<DB::Field> result;
      std::vector<std::string> fields;
      if (!read_all_fields()) fields.push_back(NextFieldName());
      return db.Read(table_name_, key, read_all_fields() ? nullptr : &fields, result);
    }
    switch (op) {
      case READ: return TransactionRead(db);
      case UPDATE: return TransactionUpdate(db);
      case SCAN: return TransactionScan(db);
      case INSERT: {
        const uint64_t key_num = transaction_insert_key_sequence_->Next();
        if (key_num >= insert_limit_)
          throw utils::Exception("phase.insert_budget exhausted");
        const auto key = BuildKeyName(key_num);
        std::vector<DB::Field> values;
        BuildValues(values);
        auto s = db.Insert(table_name_, key, values);
        // Failed inserts must not publish an acknowledged key. The driver
        // stops new admissions and invalidates the trial on any such error.
        if (s == DB::kOK) transaction_insert_key_sequence_->Acknowledge(key_num);
        return s;
      }
      case READMODIFYWRITE: {
        const auto key = BuildKeyName(NextTransactionKeyNum());
        std::vector<DB::Field> result;
        std::vector<std::string> fields;
        if (!read_all_fields()) fields.push_back(NextFieldName());
        auto s = db.Read(table_name_, key, read_all_fields() ? nullptr : &fields, result);
        if (s != DB::kOK) return s;
        std::vector<DB::Field> values;
        if (write_all_fields()) BuildValues(values);
        else BuildSingleValue(values);
        return db.Update(table_name_, key, values);
      }
      default: throw utils::Exception("unsupported phased operation");
    }
  }
  uint64_t AcknowledgedKey() const { return transaction_insert_key_sequence_->Last(); }
 private:
  uint64_t insert_limit_ = 0;
  std::unique_ptr<ZipfianGenerator> locality_;
  std::vector<bool> reverse_;
};
}  // namespace ycsbc::phases
#endif
