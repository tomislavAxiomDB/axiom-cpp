#ifndef YCSB_C_VALUE_SIZE_METRICS_H_
#define YCSB_C_VALUE_SIZE_METRICS_H_

#include "measurements.h"
#include <algorithm>
#include <array>
#include <memory>
#include <ostream>

namespace ycsbc::phases {
// Optional, bounded telemetry for variable values. Every client owns its plain
// counters; merge/read ONLY after all clients join. No per-row shared atomics,
// payload copies, additional engine calls, or allocations on the measured path.
// Histograms describe successful native calls, not whole RMW transactions.
class ValueSizeMetrics {
 public:
  static constexpr std::array<uint64_t, 10> kUpper = {
      64, 128, 256, 512, 1024, 2048, 8192, 65536, 1048576, UINT64_MAX};
  struct Latency {
    uint64_t count = 0, payload_bytes = 0, latency_ns = 0;
    std::array<uint64_t, 64> log2_us{};
    void Record(uint64_t bytes, uint64_t ns) {
      ++count; payload_bytes += bytes; latency_ns += ns;
      const uint64_t us = std::max<uint64_t>(1, ns / 1000 + (ns % 1000 != 0));
      ++log2_us.at(64 - __builtin_clzll(us));
    }
    void Add(const Latency& other) {
      count += other.count; payload_bytes += other.payload_bytes; latency_ns += other.latency_ns;
      for (size_t i = 0; i < log2_us.size(); ++i) log2_us[i] += other.log2_us[i];
    }
  };
  struct Slot {
    std::array<std::vector<uint64_t>, 2> fields;  // returned, supplied
    std::vector<uint64_t> keys; // supplied native-call keys, opt-in; not returned scan keys
    std::array<std::array<Latency, kUpper.size()>, 4> calls; // Insert, Read, Update, Scan
    explicit Slot(size_t alphabet, bool key_lengths = false) {
      for (auto& direction : fields) direction.resize(alphabet);
      if (key_lengths) keys.resize(257);
    }
  };
  struct Client {
    std::vector<Slot> slots;
    Client(size_t count, size_t alphabet, bool key_lengths) {
      slots.reserve(count);
      while (count--) slots.emplace_back(alphabet, key_lengths);
    }
  };

  ValueSizeMetrics(size_t slots, std::vector<uint32_t> alphabet, bool key_lengths = false)
      : slots_(slots), alphabet_(std::move(alphabet)), key_lengths_(key_lengths) {
    if (key_lengths_ && alphabet_.empty()) throw utils::Exception("key telemetry requires value telemetry");
    if (alphabet_.empty()) return;
    if (alphabet_.size() > 4096 || !std::is_sorted(alphabet_.begin(), alphabet_.end()) ||
        std::adjacent_find(alphabet_.begin(), alphabet_.end()) != alphabet_.end() ||
        alphabet_.back() > 1048576)
      throw utils::Exception("invalid value telemetry alphabet");
    index_.assign(size_t(alphabet_.back()) + 1, -1);
    for (size_t i = 0; i < alphabet_.size(); ++i) index_[alphabet_[i]] = int(i);
  }
  bool Enabled() const { return !alphabet_.empty(); }
  Client* RegisterClient() {
    if (!Enabled()) return nullptr;
    const uint64_t per_client = sizeof(Client) + slots_ *
        (sizeof(Slot) + (2 * alphabet_.size() + (key_lengths_ ? 257 : 0)) * sizeof(uint64_t));
    if (Bytes() + per_client > 256ULL * 1024 * 1024)
      throw utils::Exception("value telemetry exceeds256MiB bound");
    clients_.emplace_back(new Client(slots_, alphabet_.size(), key_lengths_));
    return clients_.back().get();
  }
  uint64_t Bytes() const {
    uint64_t total = sizeof(*this) + alphabet_.capacity() * sizeof(uint32_t) +
                     index_.capacity() * sizeof(int) + clients_.capacity() * sizeof(void*);
    for (const auto& client : clients_) {
      total += sizeof(Client) + client->slots.capacity() * sizeof(Slot);
      for (const auto& slot : client->slots) {
        total += slot.keys.capacity() * sizeof(uint64_t);
        for (const auto& direction : slot.fields) total += direction.capacity() * sizeof(uint64_t);
      }
    }
    return total;
  }
  void Field(Client& client, size_t slot, size_t bytes, bool supplied) const {
    if (bytes >= index_.size() || index_[bytes] < 0)
      throw utils::Exception("native value length outside selected alphabet");
    ++client.slots.at(slot).fields[supplied].at(size_t(index_[bytes]));
  }
  void Key(Client& client, size_t slot, size_t bytes) const {
    if (key_lengths_) ++client.slots.at(slot).keys.at(bytes);
  }
  void Call(Client& client, size_t slot, Operation op, uint64_t bytes, uint64_t ns) const {
    const auto bucket = std::upper_bound(kUpper.begin(), kUpper.end(), bytes) - kUpper.begin();
    if (op < INSERT || op > SCAN || size_t(bucket) >= kUpper.size())
      throw utils::Exception("unsupported value-size observation");
    client.slots.at(slot).calls.at(op).at(bucket).Record(bytes, ns);
  }
  Slot Merge(size_t slot) const {
    Slot merged(alphabet_.size(), key_lengths_);
    for (const auto& client : clients_) {
      const auto& source = client->slots.at(slot);
      for (size_t n = 0; n < merged.keys.size(); ++n) merged.keys[n] += source.keys[n];
      for (size_t d = 0; d < 2; ++d)
        for (size_t i = 0; i < alphabet_.size(); ++i) merged.fields[d][i] += source.fields[d][i];
      for (size_t op = 0; op < 4; ++op)
        for (size_t b = 0; b < kUpper.size(); ++b) merged.calls[op][b].Add(source.calls[op][b]);
    }
    return merged;
  }
  std::pair<uint64_t, uint64_t> FieldTotals(const Slot& slot, bool supplied) const {
    uint64_t count = 0, bytes = 0;
    for (size_t i = 0; i < alphabet_.size(); ++i) {
      count += slot.fields[supplied][i];
      bytes += slot.fields[supplied][i] * alphabet_[i];
    }
    return {count, bytes};
  }
  void Write(std::ostream& out, size_t slot) const {
    const auto data = Merge(slot);
    out << ",\"value_sizes\":{\"field_lengths\":{";
    for (size_t d = 0; d < 2; ++d) {
      if (d) out << ',';
      out << (d ? "\"supplied\":{" : "\"returned\":{");
      bool first = true;
      for (size_t i = 0; i < alphabet_.size(); ++i) if (data.fields[d][i]) {
        if (!first) out << ',';
        first = false; out << '"' << alphabet_[i] << "\":" << data.fields[d][i];
      }
      out << '}';
    }
    out << '}';
    if (key_lengths_) {
      out << ",\"key_lengths\":{";
      bool first = true;
      for (size_t n = 0; n < data.keys.size(); ++n) if (data.keys[n]) {
        if (!first) out << ',';
        first = false; out << '"' << n << "\":" << data.keys[n];
      }
      out << '}';
    }
    out << ",\"native_call_payload_latency\":{";
    for (size_t op = 0; op < 4; ++op) {
      if (op) out << ',';
      out << '"' << kOperationString[op] << "\":[";
      bool first = true;
      for (size_t b = 0; b < kUpper.size(); ++b) {
        const auto& c = data.calls[op][b];
        if (!c.count) continue;
        if (!first) out << ',';
        first = false;
        out << "{\"min_payload_bytes\":" << (b ? kUpper[b - 1] : 0)
            << ",\"max_payload_bytes\":" << kUpper[b] - 1
            << ",\"count\":" << c.count << ",\"payload_bytes\":" << c.payload_bytes
            << ",\"latency_ns\":" << c.latency_ns << ",\"latency_log2_us\":{";
        bool first_latency = true;
        for (size_t i = 0; i < c.log2_us.size(); ++i) if (c.log2_us[i]) {
          if (!first_latency) out << ',';
          first_latency = false; out << '"' << i << "\":" << c.log2_us[i];
        }
        out << "}}";
      }
      out << ']';
    }
    out << "}}";
  }
 private:
  size_t slots_;
  std::vector<uint32_t> alphabet_;
  std::vector<int> index_;
  std::vector<std::unique_ptr<Client>> clients_;
  bool key_lengths_;
};
}  // namespace ycsbc::phases
#endif
