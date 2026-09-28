#ifndef YCSB_C_OFFERED_SCHEDULE_H_
#define YCSB_C_OFFERED_SCHEDULE_H_

#include "phase_schedule.h"
#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <optional>
#if defined(__linux__)
#include <climits>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace ycsbc::offered {

// Request identity is independent of worker assignment, service time and queue
// rejection. Separate random domains prevent key/value generation from changing
// the offered arrival stream. This is a benchmark PRNG, not a security primitive.
inline uint64_t Random(uint64_t seed, uint64_t id, uint64_t domain) {
  uint64_t z = seed + 0x9e3779b97f4a7c15ULL * (id + 1) +
               0xd1b54a32d192ed03ULL * domain;
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31);
}
inline double Unit(uint64_t seed, uint64_t id, uint64_t domain) {
  return double(Random(seed, id, domain) >> 11) * 0x1.0p-53;
}

struct Arrival {
  uint64_t id = 0;
  uint64_t due_ns = 0;
  size_t phase = 0;
  Operation op = READ;
  bool missing_read = false; // uses existing tail padding; never changes the arrival schedule
};

class Arrivals {
 public:
  Arrivals(std::vector<phases::Phase> phases, std::vector<uint64_t> rates,
           uint64_t seed, bool poisson)
      : phases_(std::move(phases)), rates_(std::move(rates)), seed_(seed), poisson_(poisson) {
    if (phases_.empty() || phases_.size() != rates_.size())
      throw utils::Exception("one offered rate required per phase");
    for (auto rate : rates_)
      if (!rate || rate > 10000000) throw utils::Exception("offered rate must be in [1,10000000]");
  }
  std::optional<Arrival> Next() {
    while (phase_ < phases_.size()) {
      const auto &p = phases_[phase_];
      const uint64_t begin = p.begin_us * 1000, end = p.end_us * 1000;
      uint64_t due;
      if (poisson_) {
        // U is in [0,1), so log1p never sees -1. Keep sub-nanosecond
        // fractions across arrivals instead of rounding each interval.
        poisson_offset_ += -std::log1p(-Unit(Random(seed_, phase_, 17), local_, 1)) *
                           1e9 / rates_[phase_];
        if (poisson_offset_ >= double(end - begin)) { Advance(); continue; }
        due = begin + uint64_t(poisson_offset_);
      } else {
        const auto offset = static_cast<unsigned __int128>(local_) * 1000000000 / rates_[phase_];
        if (offset >= end - begin) { Advance(); continue; }
        due = begin + uint64_t(offset);
      }
      Arrival a{id_, due, phase_, p.Select(Unit(seed_, id_, 2))};
      ++id_; ++local_;
      return a;
    }
    return {};
  }
 private:
  void Advance() { ++phase_; local_ = 0; poisson_offset_ = 0; }
  std::vector<phases::Phase> phases_;
  std::vector<uint64_t> rates_;
  uint64_t seed_, id_ = 0, local_ = 0;
  size_t phase_ = 0;
  double poisson_offset_ = 0;
  bool poisson_;
};

inline std::vector<uint64_t> ParseRates(const std::string &text, size_t count) {
  std::vector<uint64_t> rates;
  size_t start = 0;
  for (;;) {
    const auto comma = text.find(',', start);
    const auto rate = phases::Integer(text.substr(start, comma - start), "offered.rates");
    if (!rate || rate > 10000000) throw utils::Exception("invalid offered rate");
    rates.push_back(rate);
    if (comma == std::string::npos) break;
    start = comma + 1;
  }
  if (rates.size() != count) throw utils::Exception("offered rate/phase count mismatch");
  return rates;
}

// The producer never waits for capacity or engine completion. A full queue is
// an explicit rejected arrival. Ownership ends after copying request metadata,
// BEFORE any engine work. Each slot's sequence separates publication from reuse.
#if defined(__linux__)
template <class T> class Queue {
 public:
  explicit Queue(size_t capacity) : limit_(capacity), slots_(std::max<size_t>(2, capacity)) {
    if (!capacity || capacity > (1u << 20)) throw utils::Exception("invalid offered queue capacity");
    ring_.reset(new Cell[slots_]);
    for (size_t i = 0; i < slots_; ++i) ring_[i].sequence.store(i, std::memory_order_relaxed);
  }
  // Exactly one producer. Failure never consumes an arrival identity.
  bool TryPush(const T &request, bool notify = true) {
    if (closed_.load(std::memory_order_acquire) ||
        (limit_ == 1 && single_size_.load(std::memory_order_relaxed)))
      return false;
    auto &cell = ring_[tail_ % slots_];
    if (cell.sequence.load(std::memory_order_acquire) != tail_) return false;
    cell.value = request;
    if (limit_ == 1) single_size_.fetch_add(1, std::memory_order_relaxed);
    const size_t size = tail_ + 1 - head_.load(std::memory_order_acquire);
    if (size > peak_.load(std::memory_order_relaxed)) peak_.store(size, std::memory_order_relaxed);
    cell.sequence.store(++tail_, std::memory_order_release);
    published_tail_.store(tail_, std::memory_order_release);
    // Seq-cst epoch/waiter handshake: a consumer either sees the published
    // slot, gets EAGAIN at futex wait, or is included in this wake. No shared
    // mutex and no engine completion are needed by the producer.
    if (notify) Notify(1);
    return true;
  }
  void Notify(size_t count) {
    // Published requests may already have been claimed by running consumers.
    // Wake only for remaining work, not for the historical publication count.
    count = std::min(count, Size());
    if (!count) return;
    epoch_.fetch_add(1);
    if (waiters_.load()) Wake(int(std::min<size_t>(count, INT_MAX)));
  }
  bool Pop(T &request) {
    for (;;) {
      for (unsigned spin = 0; spin < 32; ++spin) {
        if (TryPop(request)) return true;
        if (closed_.load(std::memory_order_acquire)) return false;
#if defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#endif
      }
      waiters_.fetch_add(1);
      const auto expected = epoch_.load();
      const bool found = TryPop(request);
      const bool closed = closed_.load(std::memory_order_acquire);
      if (!found && !closed)
        (void)::syscall(SYS_futex, reinterpret_cast<uint32_t *>(&epoch_), FUTEX_WAIT_PRIVATE,
                        expected, nullptr, nullptr, 0);
      waiters_.fetch_sub(1);
      if (found) return true;
      if (closed) return false;
    }
  }
  void Close() {
    closed_.store(true, std::memory_order_release);
    epoch_.fetch_add(1); Wake(INT_MAX);
  }
  size_t Size() const {
    const auto tail = published_tail_.load(std::memory_order_acquire);
    const auto head = head_.load(std::memory_order_acquire);
    return tail >= head ? std::min(limit_, tail - head) : 0;
  }
  size_t Peak() const { return peak_.load(std::memory_order_relaxed); }
  size_t Bytes() const { return slots_ * sizeof(Cell); }
 private:
  struct Cell { std::atomic<size_t> sequence{0}; T value{}; };
  bool TryPop(T &request) {
    auto pos = head_.load(std::memory_order_relaxed);
    Cell *cell;
    for (;;) {
      cell = &ring_[pos % slots_];
      const auto sequence = cell->sequence.load(std::memory_order_acquire);
      const auto difference = static_cast<int64_t>(sequence) - static_cast<int64_t>(pos + 1);
      if (difference == 0) {
        if (head_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) break;
      } else if (difference < 0) return false;
      else pos = head_.load(std::memory_order_relaxed);
    }
    request = cell->value;
    if (limit_ == 1) single_size_.fetch_sub(1, std::memory_order_relaxed);
    cell->sequence.store(pos + slots_, std::memory_order_release);
    return true;
  }
  void Wake(int count) {
    static_assert(sizeof(epoch_) == sizeof(uint32_t) && std::atomic<uint32_t>::is_always_lock_free);
    (void)::syscall(SYS_futex, reinterpret_cast<uint32_t *>(&epoch_), FUTEX_WAKE_PRIVATE,
                    count, nullptr, nullptr, 0);
  }
  const size_t limit_, slots_;
  std::unique_ptr<Cell[]> ring_;
  alignas(64) std::atomic<size_t> head_{0};
  alignas(64) size_t tail_ = 0;
  alignas(64) std::atomic<size_t> published_tail_{0}, peak_{0}, single_size_{0};
  alignas(64) std::atomic<uint32_t> epoch_{0}, waiters_{0};
  std::atomic<bool> closed_{false};
};
#else
template <class T> class Queue {
 public:
  explicit Queue(size_t capacity) : ring_(capacity) {
    if (!capacity || capacity > (1u << 20)) throw utils::Exception("invalid offered queue capacity");
  }
  bool TryPush(const T &request, bool notify = true) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (closed_ || size_ == ring_.size()) return false;
      ring_[(head_ + size_) % ring_.size()] = request;
      peak_ = std::max(peak_, ++size_);
    }
    if (notify) Notify(1);
    return true;
  }
  void Notify(size_t count) { while (count--) cv_.notify_one(); }
  bool Pop(T &request) {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [&] { return size_ || closed_; });
    if (!size_) return false;
    request = ring_[head_];
    head_ = (head_ + 1) % ring_.size();
    --size_;
    return true;
  }
  void Close() {
    { std::lock_guard<std::mutex> lock(mutex_); closed_ = true; }
    cv_.notify_all();
  }
  size_t Peak() { std::lock_guard<std::mutex> lock(mutex_); return peak_; }
  size_t Size() { std::lock_guard<std::mutex> lock(mutex_); return size_; }
  size_t Bytes() const { return ring_.capacity() * sizeof(T); }
 private:
  std::vector<T> ring_;
  std::mutex mutex_;
  std::condition_variable cv_;
  size_t head_ = 0, size_ = 0, peak_ = 0;
  bool closed_ = false;
};
#endif
}  // namespace ycsbc::offered
#endif
