//
//  measurements.h
//  YCSB-cpp
//
//  Copyright (c) 2020 Youngjae Lee <ls4154.lee@gmail.com>.
//

#ifndef YCSB_C_MEASUREMENTS_H_
#define YCSB_C_MEASUREMENTS_H_

#include "core_workload.h"
#include "utils/properties.h"

#include <atomic>

#ifdef HDRMEASUREMENT
#include <hdr/hdr_histogram.h>
#endif

typedef unsigned int uint;

namespace ycsbc {

class Measurements {
 public:
  virtual ~Measurements() = default;
  virtual void Report(Operation op, uint64_t latency) = 0;
  virtual std::string GetStatusMsg() = 0;
  virtual void Reset() = 0;
};

// Optional cross-cast interface. Keep Measurements' definition/vtable intact
// for qualified native adapter objects. DBWrapper resolves this once at setup,
// never with a per-operation dynamic_cast.
class ReadOutcomeMeasurements {
 public:
  virtual ~ReadOutcomeMeasurements() = default;
  virtual void ReportReadResult(uint64_t latency, DB::Status status) = 0;
};

// Diagnostic-only sink used to measure YCSB's shared measurement overhead.
// The benchmark still reports its independently counted final operation total.
class NoneMeasurements : public Measurements {
 public:
  void Report(Operation, uint64_t) override {}
  std::string GetStatusMsg() override { return "0 operations;"; }
  void Reset() override {}
};

class BasicMeasurements : public Measurements {
 public:
  BasicMeasurements();
  void Report(Operation op, uint64_t latency) override;
  std::string GetStatusMsg() override;
  void Reset() override;
 private:
  std::atomic<uint> count_[MAXOPTYPE];
  std::atomic<uint64_t> latency_sum_[MAXOPTYPE];
  std::atomic<uint64_t> latency_min_[MAXOPTYPE];
  std::atomic<uint64_t> latency_max_[MAXOPTYPE];
};

#ifdef HDRMEASUREMENT
class HdrHistogramMeasurements : public Measurements {
 public:
  HdrHistogramMeasurements();
  void Report(Operation op, uint64_t latency) override;
  std::string GetStatusMsg() override;
  void Reset() override;
 private:
  hdr_histogram *histogram_[MAXOPTYPE];
};
#endif

Measurements *CreateMeasurements(utils::Properties *props);

} // ycsbc

#endif // YCSB_C_MEASUREMENTS
