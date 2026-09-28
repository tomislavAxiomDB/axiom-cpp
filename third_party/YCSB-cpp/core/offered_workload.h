#ifndef YCSB_C_OFFERED_WORKLOAD_H_
#define YCSB_C_OFFERED_WORKLOAD_H_

#include "offered_schedule.h"
#include "offered_value_lengths.h"
#include "offered_missing_gets.h"
#include "offered_mixgraph.h"
#include "growth_key_model.h"
#include "random_byte_generator.h"

namespace ycsbc::offered {
struct Request {
  Arrival arrival;
  uint64_t key = 0;
  uint64_t enqueued_ns = 0;
  int scan_length = 0;
  uint32_t value_length = 0;  // supplied field payload; zero for Read/Scan
};

class Workload : public CoreWorkload {
 public:
  void Init(const utils::Properties &p) override {
    if (p.GetProperty("offered.key_domain") != "initial" ||
        p.GetProperty("field_len_dist", "constant") != "constant" ||
        !utils::StrToBool(p.GetProperty("readallfields", "true")) ||
        !utils::StrToBool(p.GetProperty("writeallfields", "true")))
      throw utils::Exception("offered profiles require initial domain, field_len_dist=constant and all fields; "
                             "select variable values with offered.value_lengths");
    const auto dist = p.GetProperty("requestdistribution", "uniform");
    if (dist != "uniform" && dist != "zipfian")
      throw utils::Exception("offered profile requires uniform or zipfian keys");
    if (p.GetProperty("phase.locality", "fixed") != "fixed")
      throw utils::Exception("moving locality is separate from initial offered-load curves");
    seed_ = phases::Integer(p.GetProperty("phase.seed", "20260926"), "phase.seed");
    const auto model = p.GetProperty("offered.workload_model", "ycsb");
    growth_ = model == "mixgraph-growth-variable";
    if (model != "ycsb" && model != "mixgraph-prefix" && !growth_)
      throw utils::Exception("unknown offered workload model");
    if (model == "mixgraph-prefix" || growth_) {
      if (p.GetProperty("fieldlength", "120") != (growth_ ? "120" : "43") || dist != "uniform" ||
          p.GetProperty("offered.value_lengths", "constant") != (growth_ ? "long-tail-mean120" : "constant") ||
          p.GetProperty("offered.missing_get_percent", "0") != "0")
        throw utils::Exception("MixGraph requires its declared field/size model, uniform input and no misses");
      const auto schedule = phases::ParseSchedule(p.GetProperty("phase.schedule"));
      for (const auto& phase : schedule) if (phase.name != "M1")
        throw utils::Exception("MixGraph uses named M1 scheduling slots with explicit MixGraph operation model");
      mixgraph_.reset(new axiom_bench::mixgraph::PrefixModel(
          phases::Integer(p.GetProperty("recordcount"), "recordcount")));
      mixgraph_stats_.reset(new MixGraphTelemetry(schedule.size(), growth_));
    }
    value_lengths_.Init(p);
    missing_gets_.Init(p);
    auto core = p;
    core.SetProperty("requestdistribution.expectednewkeys", "0");
    core.SetProperty("operationcount", "0");
    CoreWorkload::Init(core);
    if (record_count_ < 2 || field_count_ != 1 ||
        phases::Integer(p.GetProperty("fieldlength", "120"), "fieldlength") > 1048576)
      throw utils::Exception("offered initial profile requires >=2 keys, one bounded field");
  }
  bool DoInsert(DB &db) override {
    const auto ordinal = insert_key_sequence_->Next();
    const auto key = mixgraph_ ? mixgraph_->LoadRank(ordinal, seed_) : ordinal;
    std::vector<DB::Field> values;
    Values(key, true, mixgraph_ && !growth_ ? 43 : value_lengths_.Draw(seed_, key, true), values);
    return db.Insert(table_name_, Key(key), values) == DB::kOK;
  }
  // Called exclusively by the producer, in arrival-ID order even on overload.
  Request Prepare(const Arrival &a, axiom_bench::mixgraph::Shape* producer_shape = nullptr) {
    Request request;
    request.arrival = a;
    if (mixgraph_) {
      auto shape = mixgraph_->Draw(Random(seed_, a.id, 71) % record_count_);
      if (!producer_shape) throw utils::Exception("MixGraph requires producer shape accounting");
      using axiom_bench::mixgraph::Op;
      request.arrival.op = shape.op == Op::Get ? READ : shape.op == Op::Put ? UPDATE : SCAN;
      if (growth_ && shape.op == Op::Put) {
        if (Random(seed_, a.id, 72) & 1) {
          request.arrival.op = INSERT;
          axiom_bench::mixgraph::GrowthKey::InsertSuffix(a.id); // reject overflow before admission
        }
        shape.field_bytes = uint32_t(value_lengths_.Draw(seed_, a.id, false));
      }
      *producer_shape = shape;
      request.key = shape.key; request.value_length = shape.field_bytes;
      request.scan_length = int(shape.scan_rows);
      return request;
    }
    request.arrival.missing_read = a.op == READ && missing_gets_.Draw(seed_, a.id);
    if (a.op == INSERT) {
      if (a.id > UINT64_MAX - record_count_) throw utils::Exception("offered insert identity overflow");
      request.key = record_count_ + a.id;
    } else {
      request.key = key_chooser_->Next();
      if (request.key >= record_count_) throw utils::Exception("offered key outside loaded domain");
    }
    if (a.op == SCAN) request.scan_length = int(scan_len_chooser_->Next());
    if (a.op == INSERT || a.op == UPDATE || a.op == READMODIFYWRITE)
      request.value_length = uint32_t(value_lengths_.Draw(seed_, a.id, false));
    return request;
  }
  DB::Status Execute(DB &db, const Request &request) {
    if (request.arrival.missing_read &&
        (!missing_gets_.Enabled() || request.arrival.op != READ))
      throw utils::Exception("unexpected missing-query flag");
    auto key = Key(request.key, growth_ && request.arrival.op == INSERT ?
                   axiom_bench::mixgraph::GrowthKey::InsertSuffix(request.arrival.id) : 0);
    if (request.arrival.missing_read) key = MissingGets::AbsentKey(std::move(key));
    std::vector<DB::Field> values;
    switch (request.arrival.op) {
      case READ: {
        const auto status = db.Read(table_name_, key, nullptr, values);
        if (!request.arrival.missing_read) return status;
        return status == DB::kNotFound && values.empty() ? DB::kOK : DB::kError;
      }
      case SCAN: {
        std::vector<std::vector<DB::Field>> rows;
        return db.Scan(table_name_, key, request.scan_length, nullptr, rows);
      }
      case READMODIFYWRITE: {
        const auto status = db.Read(table_name_, key, nullptr, values);
        if (status != DB::kOK) return status;
        values.clear();
        Values(request.arrival.id, false, request.value_length, values);
        return db.Update(table_name_, key, values);
      }
      case INSERT:
      case UPDATE:
        Values(request.arrival.id, false, request.value_length, values);
        return request.arrival.op == INSERT ? db.Insert(table_name_, key, values)
                                            : db.Update(table_name_, key, values);
      default: throw utils::Exception("unsupported offered operation");
    }
  }
  const ValueLengths& value_lengths() const { return value_lengths_; }
  const MissingGets& missing_gets() const { return missing_gets_; }
  bool IsMixGraph() const { return bool(mixgraph_); }
  bool IsGrowth() const { return growth_; }
  bool VariableValues() const { return IsMixGraph() || value_lengths_.Variable(); }
  std::vector<uint32_t> TelemetryAlphabet() const {
    if (!mixgraph_ || growth_) return value_lengths_.TelemetryAlphabet();
    std::vector<uint32_t> result(1025);
    for (unsigned i = 0; i <= 1024; ++i) result[i] = i;
    return result;
  }
  const axiom_bench::mixgraph::PrefixModel* MixGraph() const { return mixgraph_.get(); }
  const MixGraphTelemetry* MixGraphStats() const { return mixgraph_stats_.get(); }
  void RecordAdmission(const Request& r, const axiom_bench::mixgraph::Shape& shape, bool accepted) {
    if (!mixgraph_stats_) return;
    // This shape lives only on the producer's stack. Workers never need range
    // or pre-correction scan metadata, so it must not enlarge every queue slot.
    const auto suffix = growth_ && r.arrival.op == INSERT ?
        axiom_bench::mixgraph::GrowthKey::InsertSuffix(r.arrival.id) : 0;
    mixgraph_stats_->Record(r.arrival.phase, shape, accepted, r.arrival.op == INSERT,
        growth_ ? axiom_bench::mixgraph::GrowthKey::Length(seed_, r.key, suffix) : 48);
  }
 private:
  std::string Key(uint64_t rank, uint64_t suffix = 0) {
    if (growth_) return axiom_bench::mixgraph::GrowthKey::Key(seed_, rank, suffix);
    return mixgraph_ ? axiom_bench::mixgraph::PrefixModel::Key(rank) : BuildKeyName(rank);
  }
  void Values(uint64_t id, bool load, uint64_t length, std::vector<DB::Field> &values) {
    // Preserve the existing constant-mode bytes and serialization exactly.
    // Length uses a separate stateless domain, never the key/arrival stream.
    utils::ThreadLocalIntEngine().seed(Random(seed_, id, load ? 31 : 32));
    if (!VariableValues()) {
      BuildValues(values);
      return;
    }
    DB::Field field;
    field.name = field_prefix_ + "0";
    field.value.reserve(length);
    RandomByteGenerator bytes;
    std::generate_n(std::back_inserter(field.value), length, [&] { return bytes.Next(); });
    values.push_back(std::move(field));
  }
  uint64_t seed_ = 0;
  bool growth_ = false;
  ValueLengths value_lengths_;
  MissingGets missing_gets_;
  std::unique_ptr<axiom_bench::mixgraph::PrefixModel> mixgraph_;
  std::unique_ptr<MixGraphTelemetry> mixgraph_stats_;
};
}  // namespace ycsbc::offered
#endif
