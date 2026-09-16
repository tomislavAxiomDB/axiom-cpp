#include "trl_map.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace axiom {

// No production pause hooks or state. The final-level lock makes the real
// Get stop after its earlier scans; the link wrapper observes its first yield.
struct TRLMapValueVisibilityTestAccess {
    static std::unique_lock<std::mutex> HoldLayoutWriter(TRLMap& map) {
        return std::unique_lock<std::mutex>(map.widen_mutex_);
    }
    static const void* LayoutIdentity(const TRLMap& map) {
        return map.layout_;  // fixtures have no structural writer
    }
    struct ChunkHold {
        std::shared_ptr<TRLMap::LevelStorage> storage;
        std::atomic<uint8_t>* lock = nullptr;
        ChunkHold(TRLMap& map, size_t level, uint64_t hash) {
            std::lock_guard<std::mutex> writer(map.widen_mutex_);
            const auto& state = map.layout_->levels.at(level);
            storage = state.storage;
            const uint64_t slot = hash >> (64 - state.cfg.bitSpacePower);
            lock = &storage->lock_bitmap[TrlSlotChunkIndex(slot)];
            uint8_t expected = 0;
            if (!lock->compare_exchange_strong(expected, 1,
                                               std::memory_order_acquire))
                throw std::runtime_error("fixture chunk was already locked");
        }
        ~ChunkHold() { Release(); }
        void Release() {
            if (lock != nullptr) lock->store(0, std::memory_order_release);
            lock = nullptr;
        }
    };
};

}  // namespace axiom

namespace {
using namespace std::chrono_literals;
using Access = axiom::TRLMapValueVisibilityTestAccess;

struct YieldGate {
    std::mutex mutex;
    std::condition_variable cv;
    bool reached = false;
    bool released = false;
    void Pause() {
        std::unique_lock<std::mutex> lock(mutex);
        reached = true;
        cv.notify_all();
        cv.wait(lock, [&] { return released; });
    }
    bool Wait() {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, 2s, [&] { return reached; });
    }
    void Release() {
        std::lock_guard<std::mutex> lock(mutex);
        released = true;
        cv.notify_all();
    }
};
thread_local YieldGate* yield_gate = nullptr;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
bool Has(const std::vector<uint16_t>& result, uint16_t value) {
    return std::find(result.begin(), result.end(), value) != result.end();
}
axiom::TRLMap::LevelConfig Config(uint16_t first, uint16_t last,
                                uint64_t suppressed = 0) {
    axiom::TRLMap::LevelConfig cfg;
    cfg.bitSpacePower = std::max(10u, axiom::kTrlSlotsPerChunkLog2);
    cfg.lookaheadBits = 8;
    cfg.valueBits = 0;  // constructor derives the necessary width
    cfg.valueMin = first;
    cfg.valueMax = last;
    cfg.read_suppressed_values = suppressed;
    return cfg;
}
void Insert(axiom::TRLMap& map, uint64_t hash, uint16_t value) {
    map.PutHashBatch(&hash, 1, value);
}

struct PausedLookup {
    Access::ChunkHold chunk;
    YieldGate gate;
    std::future<std::vector<uint16_t>> result;
    PausedLookup(axiom::TRLMap& map, size_t stop_level, uint64_t hash,
                 uint32_t only_level = axiom::TRLMap::kAllLevels)
        : chunk(map, stop_level, hash),
          result(std::async(std::launch::async, [&, hash, only_level] {
              yield_gate = &gate;
              try {
                  auto values = map.GetByHashInLevel(hash, only_level);
                  yield_gate = nullptr;
                  return values;
              } catch (...) {
                  yield_gate = nullptr;
                  throw;
              }
          })) {}
    ~PausedLookup() {
        Release();
        if (result.valid()) result.wait();
    }
    void Release() { chunk.Release(); gate.Release(); }
};

void CheckInitialMasksAndDiagnostics() {
    constexpr uint64_t hash = UINT64_C(0x1845000000000000);
    // A local mask spans two global bitmap words (values 63 and 64).
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{
        Config(62, 65, 6)});
    map.SetInsertDeltaCap(0);
    for (uint16_t value : {62, 63, 64, 65}) Insert(map, hash, value);
    Require(Has(map.GetByHash(hash), 62) && !Has(map.GetByHash(hash), 63) &&
                !Has(map.GetByHash(hash), 64) && Has(map.GetByHash(hash), 65),
            "constructor suppression mask was not seeded");
    const void* layout = Access::LayoutIdentity(map);
    map.SetValueReadSuppressed(63, false);
    map.SetValueReadSuppressed(64, false);
    Require(Access::LayoutIdentity(map) == layout &&
                Has(map.GetByHash(hash), 63) && Has(map.GetByHash(hash), 64) &&
                map.GetLevelLayout()[0].cfg.read_suppressed_values == 0,
            "old config mask hid an enabled value or diagnostics stayed stale");

    map.SetValueReadSuppressed(71, true);  // explicit pre-append lifetime fence
    auto appended = Config(70, 71, 1);
    appended.valueBits = 1;  // AddLevel requires explicit multi-value width
    Require(map.AddLevel(appended), "append fixture failed");
    Insert(map, hash, 70);
    Insert(map, hash, 71);
    Require(!Has(map.GetByHash(hash), 70) && !Has(map.GetByHash(hash), 71) &&
                map.GetLevelLayout()[1].cfg.read_suppressed_values == 3,
            "append seed cleared a fence or failed to seed its own mask");
    map.SetValueReadSuppressed(70, false);
    map.SetValueReadSuppressed(71, false);
    Require(Has(map.GetByHash(hash), 70) && Has(map.GetByHash(hash), 71),
            "appended initial config overrode atomic enable");
}

void CheckPackedDeltaAndReuse() {
    constexpr uint64_t hash = UINT64_C(0x6312000000000000);
    for (size_t cap : {size_t{0}, size_t{1000}}) {
        axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{
            Config(0, 127)});
        map.SetInsertDeltaCap(cap);
        for (uint16_t value : {4, 5, 64, 127}) Insert(map, hash, value);
        Require((map.InsertDeltaEntries() != 0) == (cap != 0),
                "fixture did not select packed/delta path");
        map.SetValueReadSuppressed(4, true);
        map.SetValueReadSuppressed(64, true);  // outside local 64-bit cfg mask
        Require(!Has(map.GetByHash(hash), 4) && !Has(map.GetByHash(hash), 64) &&
                    Has(map.GetByHash(hash), 5) && Has(map.GetByHash(hash), 127),
                "packed/delta exact suppression failed");
        map.DrainInsertDelta();
        Require(!Has(map.GetByHash(hash), 4) && !Has(map.GetByHash(hash), 64),
                "delta fold resurrected a suppressed value");
        map.RemoveRoutesByHashBatch(&hash, 1, {4, 64});
        map.NotifyBucketCreated(4);
        map.NotifyBucketCreatedCapped(64, 18);
        Insert(map, hash, 4);
        Insert(map, hash, 64);
        Require(!Has(map.GetByHash(hash), 4) && !Has(map.GetByHash(hash), 64),
                "bucket birth prematurely cleared the retirement fence");
        map.SetValueReadSuppressed(4, false);
        map.SetValueReadSuppressed(64, false);
        Require(Has(map.GetByHash(hash), 4) && Has(map.GetByHash(hash), 64),
                "published reused bucket remained hidden");
    }
}

void CheckEnableAfterDestinationScan() {
    constexpr uint64_t hash = UINT64_C(0x1743000000000000);
    // Destination deliberately precedes source in lookup order. The reader
    // has collected the hidden destination before pausing on the source lock.
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{
        Config(0, 0, 1), Config(1, 1)});
    map.SetInsertDeltaCap(0);
    Insert(map, hash, 0);
    Insert(map, hash, 1);
    const void* layout = Access::LayoutIdentity(map);
    PausedLookup lookup(map, 1, hash);
    Require(lookup.gate.Wait(), "reader never reached source lock");
    lookup.chunk.Release();  // reader stays gated; allow source removal
    auto writer_lock = Access::HoldLayoutWriter(map);
    auto enable = std::async(std::launch::async, [&] {
        map.SetValueReadSuppressed(0, false);
        map.RemoveRoutesByHash(hash, {1});
        map.SetValueReadSuppressed(1, true);
    });
    const bool completed = enable.wait_for(2s) == std::future_status::ready;
    // Always release both boundaries before joining, including on regression.
    writer_lock.unlock();
    lookup.Release();
    enable.get();
    const auto values = lookup.result.get();
    Require(completed, "value publication waited for layout writer or old RCU reader");
    Require(Access::LayoutIdentity(map) == layout,
            "atomic visibility changed the layout identity");
    Require(Has(values, 0) && !Has(values, 1),
            "old lookup lost enabled output after source removal");
}

void CheckSuppressBeforeFilterAndScopedLookup() {
    constexpr uint64_t hash = UINT64_C(0x2743000000000000);
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{
        Config(0, 0), Config(1, 1)});
    map.SetInsertDeltaCap(0);
    Insert(map, hash, 0);
    // The first candidate is already collected, but must still be filtered
    // by the later exact suppression before the result returns.
    PausedLookup lookup(map, 1, hash);
    Require(lookup.gate.Wait(), "reader never reached final-level lock");
    auto suppress = std::async(std::launch::async, [&] {
        map.SetValueReadSuppressed(0, true);
    });
    const bool completed = suppress.wait_for(2s) == std::future_status::ready;
    lookup.Release();
    suppress.get();
    const auto values = lookup.result.get();
    Require(completed && !Has(values, 0),
            "suppression waited for RCU or failed to filter captured candidate");

    // A scoped call has its own RCU lifetime and the same final atomic gate;
    // multiple scoped calls are not one cross-level snapshot.
    PausedLookup scoped(map, 0, hash, 0);
    Require(scoped.gate.Wait(), "scoped reader never reached its chunk");
    auto enable = std::async(std::launch::async, [&] {
        map.SetValueReadSuppressed(0, false);
    });
    const bool enabled = enable.wait_for(2s) == std::future_status::ready;
    scoped.Release();
    enable.get();
    const auto scoped_values = scoped.result.get();
    Require(enabled && Has(scoped_values, 0),
            "scoped lookup retained stale suppression");
}

void CheckHighValueCompatibility() {
    constexpr uint64_t hash = UINT64_C(0x4743000000000000);
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{
        Config(4094, 4097, 15)});
    map.SetInsertDeltaCap(0);
    for (uint16_t value : {4094, 4095, 4096, 4097}) Insert(map, hash, value);
    Require(map.GetByHash(hash).empty(), "mixed boundary initial mask failed");
    for (uint16_t value : {4094, 4095, 4096, 4097})
        map.SetValueReadSuppressed(value, false);
    Require(map.GetByHash(hash).size() == 4 &&
                map.GetLevelLayout()[0].cfg.read_suppressed_values == 0,
            "mixed atomic/legacy mask enable failed");
    map.SetValueReadSuppressed(4096, true);
    Require(!Has(map.GetByHash(hash), 4096) && Has(map.GetByHash(hash), 4095) &&
                map.GetLevelLayout()[0].cfg.read_suppressed_values == 4,
            "legacy high-value suppression regressed");
}

void CheckConcurrentSameWordBits() {
    constexpr uint64_t hash = UINT64_C(0x7743000000000000);
    axiom::TRLMap map(std::vector<axiom::TRLMap::LevelConfig>{Config(0, 63)});
    map.SetInsertDeltaCap(0);
    for (uint16_t value : {1, 2, 3, 63}) Insert(map, hash, value);
    std::mutex mutex;
    std::condition_variable cv;
    unsigned arrived = 0;
    bool go = false;
    std::vector<std::future<void>> workers;
    workers.reserve(4);  // no allocating push may destroy a gated future
    // All futures are created before any worker starts its RMW loop.
    try {
        for (uint16_t value : {1, 2, 3, 63})
            workers.push_back(std::async(std::launch::async, [&, value] {
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    ++arrived;
                    cv.notify_all();
                    cv.wait(lock, [&] { return go; });
                }
                for (unsigned i = 0; i < 1000; ++i) {
                    map.SetValueReadSuppressed(value, true);
                    map.SetValueReadSuppressed(value, false);
                }
                map.SetValueReadSuppressed(value, true);
            }));
    } catch (...) {
        { std::lock_guard<std::mutex> lock(mutex); go = true; }
        cv.notify_all();
        for (auto& worker : workers) worker.wait();
        throw;
    }
    {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [&] { return arrived == 4; });
        go = true;
    }
    cv.notify_all();
    for (auto& worker : workers) worker.get();
    Require(map.GetByHash(hash).empty(), "same-word concurrent updates lost a bit");
    map.SetValueReadSuppressed(2, false);
    const auto result = map.GetByHash(hash);
    Require(result.size() == 1 && result[0] == 2,
            "enabling one value changed neighboring atomic bits");
}
}  // namespace

extern "C" int __real_sched_yield() noexcept;
extern "C" int __wrap_sched_yield() noexcept {
    if (yield_gate != nullptr) {
        YieldGate* gate = yield_gate;
        yield_gate = nullptr;  // no recursive interception inside the gate
        gate->Pause();
    }
    return __real_sched_yield();
}

int main() {
    try {
        CheckInitialMasksAndDiagnostics();
        CheckPackedDeltaAndReuse();
        CheckEnableAfterDestinationScan();
        CheckSuppressBeforeFilterAndScopedLookup();
        CheckHighValueCompatibility();
        CheckConcurrentSameWordBits();
        std::cout << "TRL value visibility tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "TRL value visibility failure: " << error.what() << '\n';
        return 1;
    }
}
