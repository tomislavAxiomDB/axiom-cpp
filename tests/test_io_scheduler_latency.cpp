// IoScheduler::Mode::kLatency (docs/io_scheduler_redesign_2026-09-06.md):
// foreground never waits, background yields to a budget steered by foreground
// service latency against a baseline learned with no background in flight.
#include "io_account.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

namespace {

using axiom::IoAccount;
using axiom::IoScheduler;
using Clock = std::chrono::steady_clock;

constexpr size_t kUnit = 4096;

// Issue `n` foreground completions with the given service time. Tickets are
// acquired one at a time so bg_idle_at_issue reflects the current background.
void Foreground(IoScheduler& s, uint64_t n, uint64_t service_ns) {
    for (uint64_t i = 0; i < n; ++i) {
        const auto t = s.Acquire(IoAccount::kGetRead, kUnit, 1);
        if (!t.valid || !t.foreground) std::abort();
        s.Complete(t, service_ns, kUnit);
    }
}

bool ForegroundNeverBlocksAndBackgroundYields() {
    IoScheduler s(0, 256, IoScheduler::Mode::kLatency, /*floor=*/4, /*cap=*/8, 1500);
    // Saturate the background budget (cap 8 units).
    const auto bg = s.Acquire(IoAccount::kCompactWrite, 8 * kUnit, 1);
    if (!bg.valid || bg.foreground) { std::cerr << "bg ticket wrong\n"; return false; }
    if (s.GetStats().bg_inflight_units != 8) { std::cerr << "bg inflight != 8\n"; return false; }

    // Foreground: must return immediately, from another thread, with the
    // budget full.
    std::atomic<bool> fg_done{false};
    const auto t0 = Clock::now();
    std::thread fg([&] {
        for (int i = 0; i < 1000; ++i) {
            const auto t = s.Acquire(IoAccount::kGetRead, kUnit, 1);
            if (!t.valid || !t.foreground || t.bg_idle_at_issue) std::abort();
            s.Complete(t, 100000, kUnit);
        }
        const auto w = s.Acquire(IoAccount::kScanRead, 6 * kUnit, 6);
        if (!w.valid || !w.foreground || w.depth_weight != 6) std::abort();
        s.Complete(w, 400000, 6 * kUnit);
        fg_done.store(true, std::memory_order_release);
    });
    fg.join();
    const auto fg_ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
    if (!fg_done.load() || fg_ms > 200) {
        std::cerr << "foreground blocked behind a full background budget (" << fg_ms << " ms)\n";
        return false;
    }

    // A second background request must wait until the first completes.
    std::atomic<bool> second_granted{false};
    std::thread second([&] {
        const auto t = s.Acquire(IoAccount::kCompactRead, 4 * kUnit, 1);
        second_granted.store(true, std::memory_order_release);
        s.Complete(t, 1000000, 4 * kUnit);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    if (second_granted.load(std::memory_order_acquire)) {
        std::cerr << "background admitted past the budget\n";
        s.Complete(bg, 1000000, 8 * kUnit);
        second.join();
        return false;
    }
    s.Complete(bg, 1000000, 8 * kUnit);
    second.join();
    const auto st = s.GetStats();
    if (st.bg_inflight_units != 0 || st.bg_waits != 1 || st.bg_wait_ns == 0 ||
        st.classes[IoAccount::kCompactRead].grants != 1 ||
        st.classes[IoAccount::kGetRead].grants != 1000 ||
        st.classes[IoAccount::kScanRead].grants != 1) {
        std::cerr << "stats wrong: inflight=" << st.bg_inflight_units
                  << " waits=" << st.bg_waits << '\n';
        return false;
    }
    // Wider than the whole budget on an idle background: admitted.
    const auto huge = s.Acquire(IoAccount::kFlushWrite, 64 * kUnit, 1);
    if (!huge.valid) { std::cerr << "wide background refused when idle\n"; return false; }
    s.Complete(huge, 1000000, 64 * kUnit);
    return true;
}

bool ControllerThrottlesReleasesAndFloors() {
    IoScheduler s(0, 256, IoScheduler::Mode::kLatency, /*floor=*/4, /*cap=*/1024, 1500);
    // Baseline: 2 control windows of 256 foreground completions at 100 us with
    // no background in flight.
    Foreground(s, 512, 100000);
    auto st = s.GetStats();
    if (st.fg_base_us != 100 || st.target_us != 150 || st.ticks < 2) {
        std::cerr << "baseline not learned: base=" << st.fg_base_us
                  << " target=" << st.target_us << " ticks=" << st.ticks << '\n';
        return false;
    }
    const uint64_t start_limit = st.bg_limit_units;   // cap (1024) at start
    // Hold background so foreground samples are NOT baseline samples, then
    // run foreground slow (300 us > 150 us target): budget must shrink 25%.
    const auto held = s.Acquire(IoAccount::kCompactRead, 4 * kUnit, 1);
    Foreground(s, 256, 300000);
    st = s.GetStats();
    if (st.bg_limit_units >= start_limit || st.throttles < 1 || st.fg_base_us != 100) {
        std::cerr << "no throttle: limit=" << st.bg_limit_units << " (was " << start_limit
                  << ") throttles=" << st.throttles << " base=" << st.fg_base_us << '\n';
        return false;
    }
    const uint64_t throttled = st.bg_limit_units;
    // Foreground fast again (100 us < 0.8 * 150): budget must grow.
    Foreground(s, 256, 100000);
    st = s.GetStats();
    if (st.bg_limit_units <= throttled || st.releases < 1) {
        std::cerr << "no release: limit=" << st.bg_limit_units << " (throttled " << throttled
                  << ") releases=" << st.releases << '\n';
        return false;
    }
    // WAL I/O is foreground (never admitted) but does not steer: a window of
    // slow WAL writes must leave the budget alone.
    {
        const uint64_t before = s.GetStats().bg_limit_units;
        const uint64_t throttles_before = s.GetStats().throttles;
        for (int i = 0; i < 600; ++i) {
            const auto w = s.Acquire(IoAccount::kWalWrite, kUnit, 1);
            if (!w.valid || !w.foreground || w.steers) { std::cerr << "wal ticket wrong\n"; return false; }
            s.Complete(w, 5000000, kUnit);   // 5 ms, far above target
            const auto f = s.Acquire(IoAccount::kWalFsync, 0, 1);
            s.Complete(f, 5000000, 0);
        }
        st = s.GetStats();
        if (st.bg_limit_units != before || st.throttles != throttles_before) {
            std::cerr << "WAL latency steered the budget: " << before << " -> " << st.bg_limit_units << '\n';
            return false;
        }
    }
    // Sustained slow foreground drives the budget to the floor and not below.
    for (int i = 0; i < 40; ++i) Foreground(s, 256, 300000);
    st = s.GetStats();
    if (st.bg_limit_units != 4) {
        std::cerr << "floor not honoured: limit=" << st.bg_limit_units << '\n';
        return false;
    }
    // A background op wider than the floor still issues once the held one
    // completes (idle background).
    s.Complete(held, 1000000, 4 * kUnit);
    const auto wide = s.Acquire(IoAccount::kCompactWrite, 16 * kUnit, 1);
    if (!wide.valid) { std::cerr << "wide op refused at floor\n"; return false; }
    // Idle open: no foreground for a control interval, then a background
    // completion runs the idle tick and the budget grows from the floor.
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    s.Complete(wide, 1000000, 16 * kUnit);
    st = s.GetStats();
    if (st.bg_limit_units <= 4 || st.idle_opens < 1) {
        std::cerr << "idle open did not grow the budget: limit=" << st.bg_limit_units
                  << " idle_opens=" << st.idle_opens << '\n';
        return false;
    }
    std::cout << "latency controller: base=" << st.fg_base_us << "us target=" << st.target_us
              << "us throttles=" << st.throttles << " releases=" << st.releases
              << " idle_opens=" << st.idle_opens << " limit=" << st.bg_limit_units << '\n';
    return true;
}

// Start all 96 foreground and 8 background threads together. Fixed work per
// thread verifies admission and drain even when sanitizer/host scheduling
// delays a worker: an elapsed timer must not stop it before its first operation.
bool ConcurrentSoak() {
    IoScheduler s(0, 256, IoScheduler::Mode::kLatency, 64, 4096, 1500);
    std::mutex start_mutex;
    std::condition_variable start_cv;
    size_t ready = 0;
    bool start = false;
    const auto await_start = [&] {
        std::unique_lock<std::mutex> lock(start_mutex);
        ++ready;
        start_cv.notify_all();
        start_cv.wait(lock, [&] { return start; });
    };
    std::atomic<uint64_t> fg_ops{0}, bg_ops{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 96; ++i) {
        threads.emplace_back([&] {
            await_start();
            for (size_t operation = 0; operation < 2000; ++operation) {
                const auto t = s.Acquire(IoAccount::kScanRead, 3 * kUnit, 3);
                s.Complete(t, 150000 + (fg_ops.load(std::memory_order_relaxed) % 7) * 10000, 3 * kUnit);
                fg_ops.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    for (int i = 0; i < 8; ++i) {
        threads.emplace_back([&] {
            await_start();
            for (size_t operation = 0; operation < 200; ++operation) {
                const auto t = s.Acquire(IoAccount::kCompactWrite, 256 * kUnit, 1);
                std::this_thread::sleep_for(std::chrono::microseconds(200));
                s.Complete(t, 200000, 256 * kUnit);
                bg_ops.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    {
        std::unique_lock<std::mutex> lock(start_mutex);
        start_cv.wait(lock, [&] { return ready == threads.size(); });
        start = true;
    }
    start_cv.notify_all();
    for (auto& t : threads) t.join();
    const auto st = s.GetStats();
    if (st.bg_inflight_units != 0 || st.bg_limit_units < 64 || st.bg_limit_units > 4096 ||
        fg_ops.load() != 96 * 2000 || bg_ops.load() != 8 * 200 ||
        st.classes[IoAccount::kScanRead].grants != 96 * 2000 ||
        st.classes[IoAccount::kCompactWrite].grants != 8 * 200) {
        std::cerr << "soak: inflight=" << st.bg_inflight_units << " limit=" << st.bg_limit_units
                  << " fg=" << fg_ops.load() << " bg=" << bg_ops.load() << '\n';
        return false;
    }
    std::cout << "soak: fg_ops=" << fg_ops.load() << " bg_ops=" << bg_ops.load()
              << " limit=" << st.bg_limit_units << " ticks=" << st.ticks << '\n';
    return true;
}

}  // namespace

int main() {
    if (IoScheduler::ModeFromEnv() != IoScheduler::Mode::kLatency && std::getenv("AXIOM_IO_SCHED_MODE") == nullptr) {
        std::cerr << "default mode must be latency\n";
        return 1;
    }
    if (!ForegroundNeverBlocksAndBackgroundYields()) return 1;
    if (!ControllerThrottlesReleasesAndFloors()) return 1;
    if (!ConcurrentSoak()) return 1;
    std::cout << "latency-target I/O scheduler test passed\n";
    return 0;
}
