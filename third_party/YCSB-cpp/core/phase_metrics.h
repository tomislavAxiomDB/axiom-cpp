#ifndef YCSB_C_PHASE_METRICS_H_
#define YCSB_C_PHASE_METRICS_H_

#include "measurements.h"
#include "value_size_metrics.h"
#include <array>
#include <chrono>
#include <memory>
#include <ostream>

namespace ycsbc::phases {
using Clock = std::chrono::steady_clock;
inline uint64_t Micros(Clock::duration d) {
  return std::chrono::duration_cast<std::chrono::microseconds>(d).count();
}

// No histogram is reset or read while workers can write it. Live reporting uses
// atomic counters only; percentile calculation happens after all clients join.
struct Counter {
  std::atomic<uint64_t> count{0}, latency_ns{0}, overflow{0};
  // Cumulative coarse logical-latency buckets support interval differencing
  // without resetting an HDR histogram that a late request can still access.
  // Bucket i contains ceil(latency_ns/1000) in [2^(i-1), 2^i-1].
  std::array<std::atomic<uint64_t>, 64> latency_log2_us{};
  hdr_histogram *hist = nullptr;
  Counter();
  ~Counter();
  Counter(const Counter &) = delete;
  void Record(uint64_t ns, bool interval = false);
  void Write(std::ostream &out, bool final) const;
};

struct Slot {
  struct Missing {
    Counter calls, logical;
    std::atomic<uint64_t> confirmed{0};
  };
  std::unique_ptr<Missing> missing; // allocate ONLY when the negative-query study is enabled
  std::array<Counter, MAXOPTYPE> calls;
  std::array<Counter, MAXOPTYPE> logical;
  std::atomic<uint64_t> scan_rows{0}, scan_requested_rows{0};
  std::atomic<uint64_t> read_value_bytes{0}, write_value_bytes{0};
  std::atomic<uint64_t> read_field_name_bytes{0}, write_field_name_bytes{0};
  std::atomic<uint64_t> supplied_key_bytes{0};
  std::atomic<uint64_t> late_completions{0}, completion_us_max{0};
};

class Metrics : public Measurements, public ReadOutcomeMeasurements {
 public:
  explicit Metrics(size_t slots, std::vector<uint32_t> value_lengths = {}, bool missing_gets = false,
                   bool key_lengths = false);
  // Every client keeps its admission slot through the whole transaction,
  // including both calls of client RMW, even if a phase boundary passes.
  static thread_local size_t active_slot;
  static thread_local bool expected_read_miss;
  void Report(Operation op, uint64_t latency) override;
  void ReportReadResult(uint64_t latency, DB::Status status) override;
  std::string GetStatusMsg() override { return "phased metrics use PHASE_SAMPLE"; }
  void Reset() override;
  void Logical(size_t slot, Operation op, bool success, uint64_t ns,
               uint64_t completion_us, uint64_t deadline_us, bool expected_miss = false);
  void Write(std::ostream &out, const char *event, uint64_t elapsed_us, bool final) const;
  bool Valid() const;
  uint64_t HistogramBytes() const;
  ValueSizeMetrics &ValueSizes() { return value_sizes_; }
  // The inner DBWrapper reports exactly once per call. The outer observer
  // verifies that identity before using the same native-call duration.
  static uint64_t CallSerial() { return last_call_serial_; }
  uint64_t ObservedCallLatency(Operation op, uint64_t before) const;
  Slot &Current() { return *slots_.at(active_slot); }
  uint64_t MissingCount(size_t slot, bool logical) const {
    const auto &m = slots_.at(slot)->missing;
    return m ? (logical ? m->logical : m->calls).count.load(std::memory_order_relaxed) : 0;
  }
  uint64_t Count(size_t slot, Operation op, bool logical) const {
    const auto &s = *slots_.at(slot);
    return (logical ? s.logical : s.calls).at(op).count.load(std::memory_order_relaxed);
  }
 private:
  std::vector<std::unique_ptr<Slot>> slots_;
  ValueSizeMetrics value_sizes_;
  static thread_local const Metrics *last_call_owner_;
  static thread_local uint64_t last_call_ns_, last_call_serial_;
  static thread_local Operation last_call_op_;
};

struct ExpectedMissScope {
  const bool previous = Metrics::expected_read_miss;
  explicit ExpectedMissScope(bool missing) { Metrics::expected_read_miss = missing; }
  ~ExpectedMissScope() { Metrics::expected_read_miss = previous; }
};

// DBFactory's inner wrapper times engine calls. This outer wrapper only counts
// the common interface's returned values/rows and supplied values/key bytes.
// Scan keys are not exposed by that interface, so their bytes are NOT invented.
class ObservedDB : public DB {
 public:
  ObservedDB(std::unique_ptr<DB> db, Metrics &metrics)
      : db_(std::move(db)), metrics_(metrics), sizes_(metrics.ValueSizes().RegisterClient()) {}
  void ValidateConfiguration() override { db_->ValidateConfiguration(); }
  void Init() override { db_->Init(); }
  void PrepareForRun() override { db_->PrepareForRun(); }
  void Cleanup() override { db_->Cleanup(); }
  Status Read(const std::string &, const std::string &,
              const std::vector<std::string> *, std::vector<Field> &) override;
  Status Scan(const std::string &, const std::string &, int,
              const std::vector<std::string> *, std::vector<std::vector<Field>> &) override;
  Status Update(const std::string &, const std::string &, std::vector<Field> &) override;
  Status Insert(const std::string &, const std::string &, std::vector<Field> &) override;
  Status Delete(const std::string &, const std::string &) override;
 private:
  uint64_t Bytes(const std::string &key, const std::vector<Field> &fields, bool write);
  void SizeCall(Operation op, uint64_t bytes, uint64_t before);
  std::unique_ptr<DB> db_;
  Metrics &metrics_;
  ValueSizeMetrics::Client *sizes_;  // exclusive to this DB/client, Metrics-owned
};
}  // namespace ycsbc::phases
#endif
