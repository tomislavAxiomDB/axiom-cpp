// IoScheduler::Mode::kPressure: a class may hold its pipeline fullness's share
// of the requests in the I/O queue, rounded up to whole requests. Fullness is
// a measured count against a configured capacity: callers blocked on reads, immutable
// memtable sets against their stop limit, merge debt, or the scan work a fold
// removes.
#include "io_account.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

namespace {

using axiom::IoAccount;
using axiom::IoScheduler;
using Ticket = IoScheduler::Ticket;
constexpr size_t kUnit = 4096;

bool Require(bool ok, const char* what) {
    if (!ok) std::cerr << "FAIL " << what << '\n';
    return ok;
}

struct Pending {
    std::atomic<bool> done{false};
    Ticket ticket;
    std::thread thread;
    Pending(IoScheduler& s, IoAccount::Class c, uint32_t requests) {
        thread = std::thread([this, &s, c, requests] {
            ticket = s.Acquire(c, kUnit * requests, requests);
            done.store(true, std::memory_order_release);
        });
    }
    bool DoneWithin(int ms) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < until)
            if (done.load(std::memory_order_acquire)) return true;
            else std::this_thread::sleep_for(std::chrono::microseconds(200));
        return done.load(std::memory_order_acquire);
    }
    ~Pending() { if (thread.joinable()) thread.join(); }
};

// No pipeline is full: whatever is outstanding, nothing waits.
bool TransparentWithoutFullness() {
    IoScheduler s(0, 256, IoScheduler::Mode::kPressure);
    std::vector<Ticket> held;
    for (int i = 0; i < 400; ++i) held.push_back(s.Acquire(IoAccount::kScanRead, 5 * kUnit, 5));
    for (int i = 0; i < 64; ++i) held.push_back(s.Acquire(IoAccount::kCompactRead, 256 * kUnit, 1));
    for (int i = 0; i < 16; ++i) held.push_back(s.Acquire(IoAccount::kCompactWrite, 16 * kUnit, 1));
    for (int i = 0; i < 4; ++i) held.push_back(s.Acquire(IoAccount::kFlushWrite, 16 * kUnit, 1));
    const auto st = s.GetStats();
    bool ok = true;
    for (size_t c = 0; c < IoAccount::kNumClasses; ++c)
        ok = Require(st.classes[c].queue_ns == 0, "a class waited with no pipeline full") && ok;
    for (const auto& t : held) s.Complete(t, 1000, 0);
    const auto end = s.GetStats();
    for (size_t c = 0; c < IoAccount::kNumClasses; ++c)
        ok = Require(end.pr_outstanding[c] == 0 && end.pr_inflight[c] == 0, "accounting did not drain") && ok;
    return ok;
}

// Shares follow fullness: scans with every caller blocked (1.0) against merge
// debt at half the stop pressure (0.5), then at the stop pressure (1.0).
bool SharesFollowFullness() {
    IoScheduler s(0, 256, IoScheduler::Mode::kPressure);
    std::atomic<size_t> sets{0};
    std::atomic<uint32_t> tier{100};
    s.RegisterPressurePipeline(&sets, 4, &tier);
    s.SetCallersInside(4);
    std::vector<Ticket> scans;
    for (int i = 0; i < 4; ++i) scans.push_back(s.Acquire(IoAccount::kScanRead, kUnit, 1));
    bool ok = Require(s.GetStats().pr_weight[IoAccount::kScanRead] == 1.0, "scan fullness is not blocked callers / callers");
    // Merge writes hold a 1/3 share of the queue they join: the first always
    // issues; the second (1 * 1.5 < 6 * 0.5) and third (2 * 1.5 < 7 * 0.5)
    // are below it; a fourth would hold 3 of 8 (3 * 1.5 >= 8 * 0.5) and waits.
    const Ticket w1 = s.Acquire(IoAccount::kCompactWrite, 16 * kUnit, 1);
    const Ticket w2 = s.Acquire(IoAccount::kCompactWrite, 16 * kUnit, 1);
    const Ticket w3 = s.Acquire(IoAccount::kCompactWrite, 16 * kUnit, 1);
    Pending w4(s, IoAccount::kCompactWrite, 1);
    ok = Require(!w4.DoneWithin(30), "merge writes exceeded their fullness share") && ok;
    // Merge debt reaches the stop pressure: fullness 1.0, share 1/2 (6 < 8).
    tier.store(200);
    s.SetPipelinePressure(200, 0);
    ok = Require(w4.DoneWithin(100), "a fuller merge pipeline did not widen its share") && ok;
    w4.thread.join();
    for (const auto& t : {w1, w2, w3, w4.ticket}) s.Complete(t, 1000, 16 * kUnit);
    for (const auto& t : scans) s.Complete(t, 1000, kUnit);
    s.UnregisterPressurePipeline(&sets);
    return ok;
}

// A class below its share issues even when the queue is small: 4 scan reads
// (fullness 1.0) and one merge read and one merge write (0.375 each) are in
// flight. A second merge read holds 1 of 6 against a 3/14 share and issues;
// requiring the share to hold after the issue refused it (2/7 > 3/14), and in
// the 1B YCSB E run every class waited on the others with ~5 requests queued.
bool BelowShareIssues() {
    IoScheduler s(0, 256, IoScheduler::Mode::kPressure);
    std::atomic<size_t> sets{0};
    std::atomic<uint32_t> tier{75};
    s.RegisterPressurePipeline(&sets, 4, &tier);
    s.SetCallersInside(4);
    std::vector<Ticket> held;
    for (int i = 0; i < 4; ++i) held.push_back(s.Acquire(IoAccount::kScanRead, kUnit, 1));
    held.push_back(s.Acquire(IoAccount::kCompactRead, 256 * kUnit, 1));
    held.push_back(s.Acquire(IoAccount::kCompactWrite, 16 * kUnit, 1));
    Pending second(s, IoAccount::kCompactRead, 1);
    bool ok = Require(second.DoneWithin(100), "a merge read below its share waited");
    // Now at 2 of 7 (above 3/14): a third waits for a completion.
    Pending third(s, IoAccount::kCompactRead, 1);
    ok = Require(!third.DoneWithin(30), "a merge read above its share issued") && ok;
    second.thread.join();
    s.Complete(second.ticket, 1000, 256 * kUnit);
    s.Complete(held[4], 1000, 256 * kUnit);
    ok = Require(third.DoneWithin(100), "a completion did not wake a class below its share") && ok;
    third.thread.join();
    s.Complete(third.ticket, 1000, 256 * kUnit);
    for (size_t i = 0; i < held.size(); ++i) if (i != 4) s.Complete(held[i], 1000, kUnit);
    s.UnregisterPressurePipeline(&sets);
    return ok;
}

// Flush fullness is immutable sets against the stop limit.
bool FlushFullnessIsBacklog() {
    IoScheduler s(0, 256, IoScheduler::Mode::kPressure);
    std::atomic<size_t> sets{3};
    std::atomic<uint32_t> tier{0};
    s.RegisterPressurePipeline(&sets, 4, &tier);
    const Ticket f = s.Acquire(IoAccount::kFlushWrite, 16 * kUnit, 1);
    const bool ok = Require(s.GetStats().pr_weight[IoAccount::kFlushWrite] == 0.75,
                            "flush fullness is not immutable sets / stop sets");
    s.Complete(f, 1000, 16 * kUnit);
    s.UnregisterPressurePipeline(&sets);
    return ok;
}

// WAL classes never wait, even when every other pipeline is full.
bool WalNeverWaits() {
    IoScheduler s(0, 256, IoScheduler::Mode::kPressure);
    std::atomic<size_t> sets{4};
    std::atomic<uint32_t> tier{200};
    s.RegisterPressurePipeline(&sets, 4, &tier);
    s.SetCallersInside(64);
    std::vector<Ticket> held;
    for (int i = 0; i < 16; ++i) held.push_back(s.Acquire(IoAccount::kCompactWrite, 16 * kUnit, 1));
    for (int i = 0; i < 4; ++i) held.push_back(s.Acquire(IoAccount::kFlushWrite, 16 * kUnit, 1));
    std::vector<Ticket> wal;
    for (int i = 0; i < 32; ++i) wal.push_back(s.Acquire(IoAccount::kWalWrite, kUnit, 1));
    wal.push_back(s.Acquire(IoAccount::kWalFsync, 0, 1));
    const auto st = s.GetStats();
    bool ok = Require(st.classes[IoAccount::kWalWrite].queue_ns == 0 &&
                      st.classes[IoAccount::kWalFsync].queue_ns == 0, "a WAL operation waited");
    for (const auto& t : wal) s.Complete(t, 1000, kUnit);
    for (const auto& t : held) s.Complete(t, 1000, 16 * kUnit);
    s.UnregisterPressurePipeline(&sets);
    return ok;
}

}  // namespace

int main() {
    bool ok = true;
    std::cerr << "case TransparentWithoutFullness\n";
    ok = TransparentWithoutFullness() && ok;
    std::cerr << "case SharesFollowFullness\n";
    ok = SharesFollowFullness() && ok;
    std::cerr << "case BelowShareIssues\n";
    ok = BelowShareIssues() && ok;
    std::cerr << "case FlushFullnessIsBacklog\n";
    ok = FlushFullnessIsBacklog() && ok;
    std::cerr << "case WalNeverWaits\n";
    ok = WalNeverWaits() && ok;
    std::cout << (ok ? "PASS" : "FAIL") << " pipeline-fullness pressure scheduler\n";
    return ok ? 0 : 1;
}
