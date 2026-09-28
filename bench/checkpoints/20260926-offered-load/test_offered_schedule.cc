#include "core/offered_schedule.h"
#include <future>
#include <iostream>
#include <stdexcept>

using namespace ycsbc;
void Check(bool ok, const char *why) { if (!ok) throw std::runtime_error(why); }
template <class F> void Reject(F f) {
  bool rejected = false;
  try { f(); } catch (const utils::Exception &) { rejected = true; }
  Check(rejected, "malformed configuration accepted");
}
int main() {
  const auto phases = phases::ParseSchedule("C:10,M1:20");
  offered::Arrivals stream(phases, {1000, 2000}, 42, false);
  size_t n = 0;
  uint64_t previous = 0;
  while (auto a = stream.Next()) {
    Check(a->id == n, "noncontiguous arrival identity");
    Check(a->due_ns >= previous, "arrival time decreased");
    Check(a->phase == (n < 10 ? 0 : 1), "phase attribution");
    Check(a->due_ns == (n < 10 ? n * 1000000 : 10000000 + (n - 10) * 500000), "periodic clock");
    if (n < 10) Check(a->op == READ, "C generated a nonread");
    previous = a->due_ns; ++n;
  }
  Check(n == 50, "arrival count");
  Reject([&] { offered::ParseRates("1000,", 2); });
  Reject([&] { offered::ParseRates("0", 1); });
  Reject([&] { offered::ParseRates("-1", 1); });
  Reject([&] { offered::ParseRates("1000", 2); });
  Reject([&] { offered::ParseRates("10000001", 1); });
  Reject([&] { offered::Queue<int> invalid(0); });
  offered::Arrivals a(phases, {100000, 200000}, 123, true);
  offered::Arrivals b(phases, {100000, 200000}, 123, true);
  previous = 0; n = 0;
  while (auto x = a.Next()) {
    auto y = b.Next();
    Check(y && x->id == y->id && x->due_ns == y->due_ns && x->op == y->op, "seed replay changed");
    Check(x->due_ns >= previous && x->due_ns < 30000000, "Poisson schedule bounds");
    Check(x->due_ns >= phases[x->phase].begin_us * 1000 &&
          x->due_ns < phases[x->phase].end_us * 1000, "Poisson phase bounds");
    previous = x->due_ns; ++n;
  }
  Check(!b.Next() && n > 4500 && n < 5500, "Poisson count/replay");

  // A deliberately held consumer cannot slow, renumber, or suppress arrivals.
  offered::Queue<offered::Arrival> queue(4);
  offered::Arrivals saturated(phases, {1000, 2000}, 42, false);
  size_t accepted = 0, rejected = 0;
  while (auto x = saturated.Next()) queue.TryPush(*x) ? ++accepted : ++rejected;
  Check(accepted == 4 && rejected == 46 && queue.Peak() == 4, "capacity accounting");
  queue.Close();
  offered::Arrival item;
  for (size_t i = 0; i < 4; ++i) Check(queue.Pop(item) && item.id == i, "FIFO drain");
  Check(!queue.Pop(item) && !queue.TryPush(item), "closed queue semantics");

  offered::Queue<int> wake(1);
  std::promise<void> entered;
  auto waiting = std::async(std::launch::async, [&] { entered.set_value(); int x; return wake.Pop(x); });
  entered.get_future().wait();
  wake.Close();
  Check(!waiting.get(), "close failed to wake empty consumer");

  // Sequence reuse under concurrent readers: no duplicate, torn or lost item,
  // including a tiny physical ring wrapping many times.
  for (bool batched : {false, true})
  for (size_t capacity : {size_t(1), size_t(2), size_t(17), size_t(1024)}) {
    offered::Queue<uint64_t> concurrent(capacity);
    constexpr size_t total = 100000;
    std::vector<std::atomic<unsigned>> seen(total);
    for (auto &entry : seen) entry.store(0);
    std::vector<std::future<void>> consumers;
    for (size_t i = 0; i < 8; ++i)
      consumers.push_back(std::async(std::launch::async, [&] {
        uint64_t value;
        while (concurrent.Pop(value)) {
          Check(value < total, "torn queue item");
          ++seen[value];
        }
      }));
    size_t pending = 0;
    for (uint64_t value = 0; value < total; ++value) {
      while (!concurrent.TryPush(value, !batched)) {
        concurrent.Notify(pending); pending = 0;
        std::this_thread::yield();
      }
      if (batched && ++pending == 32) { concurrent.Notify(pending); pending = 0; }
    }
    concurrent.Notify(pending);
    concurrent.Close();
    for (auto &consumer : consumers) consumer.get();
    for (auto &entry : seen) Check(entry.load() == 1, "lost/duplicate queue item");
    Check(concurrent.Size() == 0 && concurrent.Peak() <= capacity, "queue resource bound");
  }
  std::cout << "PASS offered scheduling, replay, phase ownership, bounded overload and close\n";
}
