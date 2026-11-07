#include "io_account.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <new>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>
#include <sys/mman.h>
#include <unistd.h>

namespace axiom {
struct IoSchedulerTestPeer {
    template<class BeforeRead>
    static PressureIoGate::Weights HoldSample(const IoScheduler& scheduler, BeforeRead&& before_read) {
        const auto sample = scheduler.SamplePressurePipeline(std::forward<BeforeRead>(before_read));
        return {{0, sample.MergeWeight(), sample.MergeWeight(), sample.FlushWeight()}};
    }
    template<class AfterRead>
    static PressureIoGate::Weights HoldCapturedSample(const IoScheduler& scheduler, AfterRead&& after_read) {
        const auto sample = scheduler.SamplePressurePipeline();
        after_read();
        return {{0, sample.MergeWeight(), sample.MergeWeight(), sample.FlushWeight()}};
    }
};
} // namespace axiom

namespace {
using namespace axiom;
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
template<class Predicate> bool Until(Predicate predicate) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!predicate() && std::chrono::steady_clock::now() < end) std::this_thread::yield();
    return predicate();
}
struct Gauges {
    std::atomic<size_t> sets;
    std::atomic<uint32_t> tier;
};
class GaugePage {
public:
    GaugePage(size_t sets, uint32_t tier) {
        const long page_bytes = ::sysconf(_SC_PAGESIZE);
        Require(page_bytes > 0, "fixture page size");
        bytes_ = static_cast<size_t>(page_bytes);
        page_ = ::mmap(nullptr, bytes_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        Require(page_ != MAP_FAILED, "fixture mmap");
        gauges_ = new (page_) Gauges{sets, tier};
    }
    ~GaugePage() { if (page_ != MAP_FAILED) ::munmap(page_, bytes_); }
    GaugePage(const GaugePage&) = delete;
    GaugePage& operator=(const GaugePage&) = delete;
    Gauges* gauges() const { return gauges_; }
    void Protect() { Require(::mprotect(page_, bytes_, PROT_NONE) == 0, "fixture mprotect"); }
private:
    void* page_ = MAP_FAILED;
    Gauges* gauges_ = nullptr;
    size_t bytes_ = 0;
};
struct Hold {
    std::atomic<bool> entered{false};
    std::atomic<bool> release{false};
    void operator()() {
        entered.store(true);
        while (!release.load()) std::this_thread::yield();
    }
};
struct Workers {
    Hold& hold;
    std::vector<std::thread> threads;
    explicit Workers(Hold& boundary) : hold(boundary) {}
    void Join() {
        hold.release.store(true);
        for (auto& thread : threads) if (thread.joinable()) thread.join();
    }
    ~Workers() { Join(); }
};
bool Match(const PressureIoGate::Weights& weights, long double expected) {
    return weights[PressureIoGate::kMergeRead] == expected &&
        weights[PressureIoGate::kMergeWrite] == expected &&
        weights[PressureIoGate::kFlush] == expected;
}
void UnregisterWaitsForRead() {
    IoScheduler scheduler(0, 256, IoScheduler::Mode::kPressure);
    GaugePage page(1, 50);
    auto* gauges = page.gauges();
    IoScheduler::PressurePipeline owner;
    scheduler.RegisterPressurePipeline(owner, &gauges->sets, 4, &gauges->tier);
    Hold hold;
    PressureIoGate::Weights observed{};
    std::atomic<bool> started{false}, returned{false};
    Workers workers(hold);
    workers.threads.emplace_back([&] {
        observed = IoSchedulerTestPeer::HoldSample(scheduler, [&] { hold(); });
    });
    Require(Until([&] { return hold.entered.load(); }), "sample did not hold borrowed pointers");
    workers.threads.emplace_back([&] {
        started.store(true);
        scheduler.UnregisterPressurePipeline(owner);
        returned.store(true);
    });
    Require(Until([&] { return started.load(); }), "unregister worker did not start");
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    const bool returned_early = returned.load();
    workers.Join();
    Require(!returned_early && returned.load() && Match(observed, 0.25L),
            "unregister returned before accepted gauge read completed");
    page.Protect();
    Require(Match(scheduler.PressureWeights(), 0), "unregistered weights read retired counters");
    Require(scheduler.PressureFullness(IoAccount::kFlushWrite) == 0 &&
                scheduler.PressureFullness(IoAccount::kCompactRead) == 0,
            "individual pressure read retained retired counters");
    Require(scheduler.GetStats().pr_weight[IoAccount::kCompactWrite] == 0,
            "stats retained retired counters");
}
void RegistrationWaitsAndRetainsBothOwners() {
    IoScheduler scheduler(0, 256, IoScheduler::Mode::kPressure);
    GaugePage old_page(1, 50), replacement(9, 150);
    auto* old = old_page.gauges();
    auto* next = replacement.gauges();
    IoScheduler::PressurePipeline first, second;
    scheduler.RegisterPressurePipeline(first, &old->sets, 4, &old->tier);
    Hold hold;
    PressureIoGate::Weights observed{};
    std::atomic<bool> started{false}, returned{false};
    Workers workers(hold);
    workers.threads.emplace_back([&] {
        observed = IoSchedulerTestPeer::HoldSample(scheduler, [&] { hold(); });
    });
    Require(Until([&] { return hold.entered.load(); }), "replacement sample did not enter");
    workers.threads.emplace_back([&] {
        started.store(true);
        scheduler.RegisterPressurePipeline(second, &next->sets, 12, &next->tier);
        returned.store(true);
    });
    Require(Until([&] { return started.load(); }), "replacement worker did not start");
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    const bool returned_early = returned.load();
    workers.Join();
    Require(!returned_early && returned.load() && Match(observed, 0.25L),
            "replacement raced an old gauge reader");
    first.SetFoldRelief(0.9);
    Require(scheduler.PressureFullness(IoAccount::kCompactWrite) == 0.9,
            "registration replaced a still-live owner's gauges");
    scheduler.UnregisterPressurePipeline(first);
    first.SetFoldRelief(0.99);
    old_page.Protect();
    Require(Match(scheduler.PressureWeights(), 0.75L), "stale owner changed replacement weights");
    second.SetFoldRelief(0.875);
    Require(scheduler.PressureFullness(IoAccount::kCompactWrite) == 0.875L,
            "replacement lost owner-specific relief");
    scheduler.UnregisterPressurePipeline(second);
    replacement.Protect();
    Require(Match(scheduler.PressureWeights(), 0), "replacement unregister retained counters");
}
void ConcurrentRetirement() {
    IoScheduler scheduler(0, 256, IoScheduler::Mode::kPressure);
    std::atomic<bool> stop{false}, bad{false};
    std::atomic<size_t> samples{0};
    struct Samplers {
        std::atomic<bool>& stop;
        std::vector<std::thread> threads;
        ~Samplers() {
            stop.store(true);
            for (auto& thread : threads) if (thread.joinable()) thread.join();
        }
    } samplers{stop, {}};
    for (unsigned i = 0; i < 4; ++i) samplers.threads.emplace_back([&] {
        while (!stop.load()) {
            const auto weights = scheduler.PressureWeights();
            const auto stats = scheduler.GetStats();
            const auto valid = [](long double value) { return value == 0 || value == 0.25L || value == 0.75L; };
            if (!valid(weights[PressureIoGate::kFlush]) || !Match(weights, weights[PressureIoGate::kFlush]) ||
                !valid(stats.pr_weight[IoAccount::kFlushWrite]) ||
                stats.pr_weight[IoAccount::kFlushWrite] != stats.pr_weight[IoAccount::kCompactRead] ||
                stats.pr_weight[IoAccount::kCompactRead] != stats.pr_weight[IoAccount::kCompactWrite]) bad.store(true);
            ++samples;
        }
    });
    Require(Until([&] { return samples.load() >= 4; }), "concurrent samplers did not start");
    // Bounded stress for ordinary and sanitizer gates. Recently retired gauge
    // pages remain PROT_NONE, making a late dereference fail deterministically.
    std::vector<std::unique_ptr<GaugePage>> retired;
    for (size_t i = 0; i < 512; ++i) {
        auto page = std::make_unique<GaugePage>(i % 2 ? 9 : 1, i % 2 ? 150 : 50);
        auto* gauges = page->gauges();
        IoScheduler::PressurePipeline owner;
        scheduler.RegisterPressurePipeline(owner, &gauges->sets, i % 2 ? 12 : 4, &gauges->tier);
        std::this_thread::yield();
        scheduler.UnregisterPressurePipeline(owner);
        page->Protect();
        retired.push_back(std::move(page));
        if (retired.size() > 16) retired.erase(retired.begin());
    }
    stop.store(true);
    for (auto& thread : samplers.threads) thread.join();
    Require(!bad.load() && samples.load() >= 4, "pressure sample mixed registration generations");
    Require(Match(scheduler.PressureWeights(), 0), "stress left registered gauge pointers");
}
void CoexistingOwnersAndEitherCloseOrder() {
    for (bool close_first : {false, true}) {
        IoScheduler scheduler(0, 256, IoScheduler::Mode::kPressure);
        GaugePage a_page(2, 100), b_page(3, 50);
        auto* a = a_page.gauges();
        auto* b = b_page.gauges();
        IoScheduler::PressurePipeline first, second;
        scheduler.RegisterPressurePipeline(first, &a->sets, 4, &a->tier);
        scheduler.RegisterPressurePipeline(second, &b->sets, 12, &b->tier);
        first.SetCallersInside(2);
        second.SetCallersInside(6);
        first.SetPipelinePressure(100, 90);
        second.SetPipelinePressure(50, 150);
        const auto read = scheduler.Acquire(IoAccount::kGetRead, 4096);
        auto stats = scheduler.GetStats();
        Require(stats.pr_steps == 8 && stats.pr_weight[IoAccount::kGetRead] == 0.125 &&
                    stats.pr_weight[IoAccount::kFlushWrite] == 0.5 &&
                    stats.pr_weight[IoAccount::kCompactWrite] == 0.5 &&
                    stats.tier_pressure == 100 && stats.flush_pressure == 150,
                "coexisting owners lost callers or independently normalized pressure");
        scheduler.Complete(read, 1000, 4096);
        auto& closed = close_first ? first : second;
        auto& survivor = close_first ? second : first;
        auto& closed_page = close_first ? a_page : b_page;
        scheduler.UnregisterPressurePipeline(closed);
        scheduler.UnregisterPressurePipeline(closed);
        closed_page.Protect();
        closed.SetCallersInside(999);
        closed.SetFoldRelief(1);
        closed.SetPipelinePressure(200, 200);
        stats = scheduler.GetStats();
        Require(stats.pr_steps == (close_first ? 6u : 2u) &&
                    stats.pr_weight[IoAccount::kFlushWrite] == (close_first ? 0.25 : 0.5) &&
                    stats.pr_weight[IoAccount::kCompactWrite] == (close_first ? 0.25 : 0.5) &&
                    stats.tier_pressure == (close_first ? 50u : 100u) &&
                    stats.flush_pressure == (close_first ? 150u : 90u),
                "closing either owner changed the survivor or read retired gauges");
        survivor.SetFoldRelief(0.875);
        Require(scheduler.PressureFullness(IoAccount::kCompactRead) == 0.875L,
                "surviving owner cannot update its relief");
        scheduler.UnregisterPressurePipeline(survivor);
        Require(scheduler.GetStats().pr_steps == 0 && Match(scheduler.PressureWeights(), 0),
                "closing all owners left stale pressure");
    }
}

void ScopeExitUnregisters() {
    IoScheduler scheduler(0, 256, IoScheduler::Mode::kPressure);
    GaugePage page(1, 50);
    auto* gauges = page.gauges();
    try {
        IoScheduler::PressurePipeline owner;
        scheduler.RegisterPressurePipeline(owner, &gauges->sets, 4, &gauges->tier);
        owner.SetCallersInside(7);
        throw 1;
    } catch (int) {}
    page.Protect();
    Require(scheduler.GetStats().pr_steps == 0 && Match(scheduler.PressureWeights(), 0),
            "throwing owner left a borrowed registration");
}

void CapturedWeightsOutliveOwners() {
    IoScheduler scheduler(0, 256, IoScheduler::Mode::kPressure);
    GaugePage page(3, 150);
    IoScheduler::PressurePipeline owner;
    scheduler.RegisterPressurePipeline(owner, &page.gauges()->sets, 4, &page.gauges()->tier);
    Hold hold;
    Workers workers(hold);
    PressureIoGate::Weights captured{};
    std::atomic<bool> retired{false};
    workers.threads.emplace_back([&] {
        captured = IoSchedulerTestPeer::HoldCapturedSample(scheduler, [&] { hold(); });
    });
    Require(Until([&] { return hold.entered.load(); }), "numeric sample did not leave borrowed read");
    workers.threads.emplace_back([&] {
        scheduler.UnregisterPressurePipeline(owner);
        page.Protect();
        retired.store(true);
    });
    const bool retired_before_normalization = Until([&] { return retired.load(); });
    workers.Join();
    Require(retired_before_normalization && Match(captured, 0.75L),
            "weight normalization retained the registration lock or borrowed owner storage");
}

void FractionsPreserveIndependentCapacity() {
    IoScheduler scheduler(0, 256, IoScheduler::Mode::kPressure);
    GaugePage a(2, 500), b(7, 0), disabled(SIZE_MAX, 0);
    IoScheduler::PressurePipeline first, second, third;
    scheduler.RegisterPressurePipeline(first, &a.gauges()->sets, 3, &a.gauges()->tier);
    scheduler.RegisterPressurePipeline(second, &b.gauges()->sets, 12, &b.gauges()->tier);
    scheduler.RegisterPressurePipeline(third, &disabled.gauges()->sets, 0, &disabled.gauges()->tier);
    first.SetCallersInside(UINT64_MAX);
    second.SetCallersInside(1);
    Require(scheduler.PressureFullness(IoAccount::kFlushWrite) == 2.0L / 3 &&
            scheduler.PressureFullness(IoAccount::kCompactRead) == 1 &&
            scheduler.GetStats().pr_steps == UINT64_MAX,
            "fraction selection, tier cap or caller saturation changed");
    scheduler.UnregisterPressurePipeline(first);
    scheduler.UnregisterPressurePipeline(second);
    scheduler.RegisterPressurePipeline(first, &a.gauges()->sets, SIZE_MAX, &a.gauges()->tier);
    scheduler.RegisterPressurePipeline(second, &b.gauges()->sets, SIZE_MAX - 1, &b.gauges()->tier);
    a.gauges()->sets = SIZE_MAX - 1;
    b.gauges()->sets = SIZE_MAX - 2;
    Require(scheduler.PressureFullness(IoAccount::kFlushWrite) ==
                static_cast<long double>(SIZE_MAX - 1) / SIZE_MAX,
            "large owner capacities overflowed fraction comparison");
    b.gauges()->sets = SIZE_MAX;
    Require(scheduler.PressureFullness(IoAccount::kFlushWrite) == 1,
            "overfull owner was not capped at one");
}
} // namespace

int main() {
    try {
        UnregisterWaitsForRead();
        RegistrationWaitsAndRetainsBothOwners();
        CoexistingOwnersAndEitherCloseOrder();
        ScopeExitUnregisters();
        CapturedWeightsOutliveOwners();
        FractionsPreserveIndependentCapacity();
        ConcurrentRetirement();
        std::cout << "PASS pressure gauge lifetime and owner-specific registration\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
