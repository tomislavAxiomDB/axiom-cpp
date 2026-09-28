#include "phase_metrics.h"
#include "utils/utils.h"
#include <algorithm>

namespace ycsbc::phases {
namespace {
constexpr int64_t kMaxLatencyUs = 21600000000LL;  // six hours; overflow fails trial
void Max(std::atomic<uint64_t> &dst, uint64_t n) {
  auto old = dst.load(std::memory_order_relaxed);
  while (old < n && !dst.compare_exchange_weak(old, n, std::memory_order_relaxed)) {}
}
}
Counter::Counter() {
  for (auto &bucket : latency_log2_us) bucket.store(0, std::memory_order_relaxed);
  if (hdr_init(1, kMaxLatencyUs, 3, &hist)) throw utils::Exception("phase HDR allocation failed");
}
Counter::~Counter() { hdr_close(hist); }
void Counter::Record(uint64_t ns, bool interval) {
  if (!hdr_record_value_atomic(hist, std::max<uint64_t>(1, ns / 1000)))
    overflow.fetch_add(1, std::memory_order_relaxed);
  latency_ns.fetch_add(ns, std::memory_order_relaxed);
  if (interval) {
    const uint64_t us = std::max<uint64_t>(1, ns / 1000 + (ns % 1000 != 0));
    const unsigned bin = 64 - __builtin_clzll(us);
    latency_log2_us.at(bin).fetch_add(1, std::memory_order_relaxed);
  }
  count.fetch_add(1, std::memory_order_relaxed);
}
void Counter::Write(std::ostream &out, bool final) const {
  const uint64_t n = count.load(std::memory_order_relaxed);
  const uint64_t total_ns = latency_ns.load(std::memory_order_relaxed);
  out << "{\"count\":" << n << ",\"latency_ns\":" << total_ns
      << ",\"histogram_overflow\":" << overflow.load(std::memory_order_relaxed);
  out << ",\"latency_log2_us\":{";
  bool first = true;
  for (size_t i = 0; i < latency_log2_us.size(); ++i) {
    const auto value = latency_log2_us[i].load(std::memory_order_relaxed);
    if (!value) continue;
    if (!first) out << ',';
    first = false;
    out << '"' << i << "\":" << value;
  }
  out << '}';
  if (final) {
    out << ",\"histogram_count\":" << hist->total_count
        << ",\"mean_us\":" << (n ? double(total_ns) / n / 1000.0 : 0)
        << ",\"p50_us\":" << hdr_value_at_percentile(hist, 50)
        << ",\"p95_us\":" << hdr_value_at_percentile(hist, 95)
        << ",\"p99_us\":" << hdr_value_at_percentile(hist, 99)
        << ",\"p999_us\":" << hdr_value_at_percentile(hist, 99.9)
        << ",\"max_us\":" << hdr_max(hist);
  }
  out << '}';
}
thread_local size_t Metrics::active_slot = 0;
thread_local bool Metrics::expected_read_miss = false;
thread_local const Metrics *Metrics::last_call_owner_ = nullptr;
thread_local uint64_t Metrics::last_call_ns_ = 0, Metrics::last_call_serial_ = 0;
thread_local Operation Metrics::last_call_op_ = INSERT;
Metrics::Metrics(size_t slots, std::vector<uint32_t> value_lengths, bool missing_gets, bool key_lengths)
    : value_sizes_(slots, std::move(value_lengths), key_lengths) {
  if (!slots || slots > 9) throw utils::Exception("invalid phase metric slot count");
  if (missing_gets && value_sizes_.Enabled()) throw utils::Exception("combined value/missing study not qualified");
  for (size_t i = 0; i < slots; ++i) {
    slots_.emplace_back(new Slot);
    if (missing_gets) slots_.back()->missing.reset(new Slot::Missing);
  }
}
void Metrics::ReportReadResult(uint64_t ns, DB::Status status) {
  if (expected_read_miss && status == DB::kNotFound) {
    auto &slot = Current();
    if (!slot.missing) throw utils::Exception("unconfigured expected-miss measurement");
    slot.missing->calls.Record(ns);
  } else Report(status == DB::kOK ? READ : READ_FAILED, ns);
}
void Metrics::Report(Operation op, uint64_t ns) {
  Current().calls.at(op).Record(ns);
  if (value_sizes_.Enabled()) {
    last_call_owner_ = this; last_call_ns_ = ns; last_call_op_ = op; ++last_call_serial_;
  }
}
uint64_t Metrics::ObservedCallLatency(Operation op, uint64_t before) const {
  if (last_call_owner_ != this || last_call_op_ != op || last_call_serial_ != before + 1)
    throw utils::Exception("value telemetry missing/ambiguous native-call duration");
  return last_call_ns_;
}
void Metrics::Reset() { throw utils::Exception("phase metrics must never be reset"); }
void Metrics::Logical(size_t slot, Operation op, bool ok, uint64_t ns,
                      uint64_t end_us, uint64_t deadline_us, bool expected_miss) {
  auto &s = *slots_.at(slot);
  if (expected_miss && ok) {
    if (op != READ || !s.missing) throw utils::Exception("invalid expected-miss logical class");
    s.missing->logical.Record(ns, true);
  } else s.logical.at(ok ? op : static_cast<Operation>(op + INSERT_FAILED)).Record(ns, true);
  if (end_us >= deadline_us) s.late_completions.fetch_add(1, std::memory_order_relaxed);
  Max(s.completion_us_max, end_us);
}
bool Metrics::Valid() const {
  for (size_t slot = 0; slot < slots_.size(); ++slot) {
    const auto &s = slots_[slot];
    for (const auto *a : {&s->calls, &s->logical}) {
      for (int i = 0; i < MAXOPTYPE; ++i) {
        const auto &c = a->at(i);
        if (c.overflow.load() || uint64_t(c.hist->total_count) != c.count.load() ||
            (i >= INSERT_FAILED && c.count.load())) return false;
      }
    }
    if (s->missing) {
      for (const auto* c : {&s->missing->calls, &s->missing->logical})
        if (c->overflow.load() || uint64_t(c->hist->total_count) != c->count.load()) return false;
      if (s->missing->calls.count.load() != s->missing->confirmed.load()) return false;
    }
    if (value_sizes_.Enabled()) {
      const auto sizes = value_sizes_.Merge(slot);
      if (!sizes.keys.empty()) {
        uint64_t count = 0, bytes = 0, calls = 0;
        for (size_t n = 0; n < sizes.keys.size(); ++n) {
          count += sizes.keys[n]; bytes += n * sizes.keys[n];
        }
        for (size_t op = INSERT; op <= SCAN; ++op) calls += s->calls[op].count.load();
        if (count != calls || bytes != s->supplied_key_bytes.load()) return false;
      }
      uint64_t read_bytes = 0, write_bytes = 0;
      for (size_t op = 0; op < sizes.calls.size(); ++op) {
        uint64_t count = 0, ns = 0;
        for (const auto &band : sizes.calls[op]) {
          uint64_t histogram_count = 0;
          for (const auto n : band.log2_us) histogram_count += n;
          if (histogram_count != band.count) return false;
          count += band.count; ns += band.latency_ns;
          (op == INSERT || op == UPDATE ? write_bytes : read_bytes) += band.payload_bytes;
        }
        if (count != s->calls[op].count.load() || ns != s->calls[op].latency_ns.load()) return false;
      }
      if (read_bytes != s->read_value_bytes.load() || write_bytes != s->write_value_bytes.load()) return false;
      const auto returned = value_sizes_.FieldTotals(sizes, false);
      const auto supplied = value_sizes_.FieldTotals(sizes, true);
      if (returned.first != s->calls[READ].count.load() + s->scan_rows.load() ||
          supplied.first != s->calls[INSERT].count.load() + s->calls[UPDATE].count.load() ||
          returned.second != read_bytes || supplied.second != write_bytes) return false;
    }
  }
  return true;
}
uint64_t Metrics::HistogramBytes() const {
  uint64_t bytes = 0;
  for (const auto &s : slots_)
    for (const auto *a : {&s->calls, &s->logical})
      for (const auto &c : *a) bytes += hdr_get_memory_size(c.hist) + sizeof(c.latency_log2_us);
  for (const auto &s : slots_) if (s->missing)
    for (const auto *c : {&s->missing->calls, &s->missing->logical})
      bytes += hdr_get_memory_size(c->hist) + sizeof(c->latency_log2_us);
  return bytes;
}
void Metrics::Write(std::ostream &out, const char *event, uint64_t elapsed_us, bool final) const {
  out << "{\"event\":\"" << event << "\",\"elapsed_us\":" << elapsed_us << ",\"slots\":[";
  for (size_t i = 0; i < slots_.size(); ++i) {
    if (i) out << ',';
    const auto &s = *slots_[i];
    out << "{\"slot\":" << i;
    for (bool logical : {false, true}) {
      out << (logical ? ",\"logical\":{" : ",\"calls\":{");
      const auto &a = logical ? s.logical : s.calls;
      bool first = true;
      for (int op = 0; op < MAXOPTYPE; ++op) {
        if (!a[op].count.load(std::memory_order_relaxed)) continue;
        if (!first) out << ',';
        first = false;
        out << '"' << kOperationString[op] << "\":";
        a[op].Write(out, final);
      }
      if (s.missing) {
        const auto &missing = logical ? s.missing->logical : s.missing->calls;
        if (missing.count.load(std::memory_order_relaxed)) {
          if (!first) out << ',';
          out << "\"READ_MISS\":"; missing.Write(out, final);
        }
      }
      out << '}';
    }
    out << ",\"scan_rows\":" << s.scan_rows.load(std::memory_order_relaxed)
        << ",\"scan_requested_rows\":" << s.scan_requested_rows.load(std::memory_order_relaxed)
        << ",\"read_value_bytes\":" << s.read_value_bytes.load(std::memory_order_relaxed)
        << ",\"write_value_bytes\":" << s.write_value_bytes.load(std::memory_order_relaxed)
        << ",\"read_field_name_bytes\":" << s.read_field_name_bytes.load(std::memory_order_relaxed)
        << ",\"write_field_name_bytes\":" << s.write_field_name_bytes.load(std::memory_order_relaxed)
        << ",\"supplied_key_bytes\":" << s.supplied_key_bytes.load(std::memory_order_relaxed)
        << ",\"late_completions\":" << s.late_completions.load(std::memory_order_relaxed)
        << ",\"completion_us_max\":" << s.completion_us_max.load(std::memory_order_relaxed);
    // Never inspect the non-atomic per-client size counters during live samples.
    if (final && value_sizes_.Enabled()) value_sizes_.Write(out, i);
    if (s.missing) out << ",\"confirmed_read_misses\":" << s.missing->confirmed.load(std::memory_order_relaxed);
    out << '}';
  }
  out << "]}\n";
}

uint64_t ObservedDB::Bytes(const std::string &key, const std::vector<Field> &fields, bool write) {
  auto &s = metrics_.Current();
  uint64_t values = 0, names = 0;
  for (const auto &f : fields) {
    values += f.value.size(); names += f.name.size();
    if (sizes_) metrics_.ValueSizes().Field(*sizes_, Metrics::active_slot, f.value.size(), write);
  }
  (write ? s.write_value_bytes : s.read_value_bytes).fetch_add(values, std::memory_order_relaxed);
  (write ? s.write_field_name_bytes : s.read_field_name_bytes).fetch_add(names, std::memory_order_relaxed);
  s.supplied_key_bytes.fetch_add(key.size(), std::memory_order_relaxed);
  if (sizes_) metrics_.ValueSizes().Key(*sizes_, Metrics::active_slot, key.size());
  return values;
}
void ObservedDB::SizeCall(Operation op, uint64_t bytes, uint64_t before) {
  if (sizes_) metrics_.ValueSizes().Call(*sizes_, Metrics::active_slot, op, bytes,
                                       metrics_.ObservedCallLatency(op, before));
}
DB::Status ObservedDB::Read(const std::string &t, const std::string &k,
                          const std::vector<std::string> *f, std::vector<Field> &r) {
  const auto before = sizes_ ? Metrics::CallSerial() : 0;
  auto s = db_->Read(t, k, f, r);
  if (s == kOK) SizeCall(READ, Bytes(k, r, false), before);
  else if (s == kNotFound && Metrics::expected_read_miss) {
    auto &slot = metrics_.Current();
    if (!slot.missing || !r.empty()) throw utils::Exception("invalid expected absent-Get result");
    slot.missing->confirmed.fetch_add(1, std::memory_order_relaxed);
    slot.supplied_key_bytes.fetch_add(k.size(), std::memory_order_relaxed);
  }
  return s;
}
DB::Status ObservedDB::Scan(const std::string &t, const std::string &k, int n,
                          const std::vector<std::string> *f, std::vector<std::vector<Field>> &r) {
  const auto before = sizes_ ? Metrics::CallSerial() : 0;
  auto status = db_->Scan(t, k, n, f, r);
  if (status == kOK) {
    auto &s = metrics_.Current();
    uint64_t values = 0, names = 0;
    for (const auto &row : r) for (const auto &v : row) {
      values += v.value.size(); names += v.name.size();
      if (sizes_) metrics_.ValueSizes().Field(*sizes_, Metrics::active_slot, v.value.size(), false);
    }
    s.scan_rows.fetch_add(r.size(), std::memory_order_relaxed);
    s.scan_requested_rows.fetch_add(n, std::memory_order_relaxed);
    s.read_value_bytes.fetch_add(values, std::memory_order_relaxed);
    s.read_field_name_bytes.fetch_add(names, std::memory_order_relaxed);
    s.supplied_key_bytes.fetch_add(k.size(), std::memory_order_relaxed);
    if (sizes_) metrics_.ValueSizes().Key(*sizes_, Metrics::active_slot, k.size());
    SizeCall(SCAN, values, before);
  }
  return status;
}
DB::Status ObservedDB::Update(const std::string &t, const std::string &k, std::vector<Field> &v) {
  const auto before = sizes_ ? Metrics::CallSerial() : 0;
  auto s = db_->Update(t, k, v);
  if (s == kOK) SizeCall(UPDATE, Bytes(k, v, true), before);
  return s;
}
DB::Status ObservedDB::Insert(const std::string &t, const std::string &k, std::vector<Field> &v) {
  const auto before = sizes_ ? Metrics::CallSerial() : 0;
  auto s = db_->Insert(t, k, v);
  if (s == kOK) SizeCall(INSERT, Bytes(k, v, true), before);
  return s;
}
DB::Status ObservedDB::Delete(const std::string &t, const std::string &k) { return db_->Delete(t, k); }
}  // namespace ycsbc::phases
