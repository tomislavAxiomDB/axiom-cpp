#include "trl_map.h"
#include "io_retry.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <new>
#include <stdexcept>
#include <vector>

namespace {
thread_local uint64_t watched_handle = 0;
thread_local int pins = 0;
thread_local size_t pin_calls = 0;
thread_local bool fail_result_allocation = false;
thread_local bool allocation_failed = false;
}
extern "C" void* __real_rinne_pin_and_translate_v14(uint64_t);
extern "C" void __real_rinne_release_v14(uint64_t);
extern "C" void* __wrap_rinne_pin_and_translate_v14(uint64_t handle) {
    void* result = __real_rinne_pin_and_translate_v14(handle);
    if (handle == watched_handle) { ++pins; ++pin_calls; }
    return result;
}
extern "C" void __wrap_rinne_release_v14(uint64_t handle) {
    if (handle == watched_handle) --pins;
    __real_rinne_release_v14(handle);
}
void* operator new(std::size_t bytes) {
    // Fail only while the real lookup owns its entries pin, after all fixture
    // setup and RCU registration. This targets result-vector growth.
    if (fail_result_allocation && pins != 0) {
        fail_result_allocation = false;
        allocation_failed = true;
        throw std::bad_alloc();
    }
    if (void* memory = std::malloc(bytes ? bytes : 1)) return memory;
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { ::operator delete(memory); }
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete[](void* memory) noexcept { ::operator delete(memory); }
void operator delete[](void* memory, std::size_t) noexcept { ::operator delete(memory); }

namespace axiom {
struct TRLMapReadFailureTestAccess {
    enum class Damage { None, Empty, ValueWidth, MissingRun };
    // This fixture has no writers, governor, checkpoint worker or migration.
    // It retains the storage and repairs only test-owned metadata before the
    // map is destroyed. No packed bytes or production route authority change.
    class SavedChunk {
    public:
        SavedChunk(TRLMap& map, Damage damage)
            : level_(map.layout_->levels.at(0)), storage_(level_.storage),
              widths_(level_.value_widths) {
            lock_ = &storage_->lock_bitmap[0];
            if (lock_->exchange(1, std::memory_order_acquire) != 0)
                throw std::runtime_error("fixture chunk is unexpectedly locked");
            chunk_ = TRLMap::LoadLevelChunk(level_, level_.baseChunk);
            if (!chunk_ || !chunk_->entries_handle || chunk_->elementCount != 1) {
                lock_->store(0, std::memory_order_release);
                throw std::runtime_error("fixture must own one physical packed route");
            }
            bitmap_ = chunk_->bitmap;
            count_ = chunk_->elementCount;
            watched_handle = TrlEntriesRuntimeHandle(chunk_->entries_handle);
            pins = 0; pin_calls = 0;
            if (damage == Damage::Empty) chunk_->elementCount = 0;
            if (damage == Damage::ValueWidth) level_.value_widths.resize(1);
            if (damage == Damage::MissingRun) {
                // Slot zero has the sole route. Claim a second occupied slot
                // with no packed run while leaving the original bytes intact.
                chunk_->bitmap[0] |= 2;
                query_ = uint64_t{1} << (64 - level_.cfg.bitSpacePower);
            }
            lock_->store(0, std::memory_order_release);
        }
        ~SavedChunk() { Restore(); }
        bool Unlocked() const { return lock_->load(std::memory_order_acquire) == 0; }
        uint64_t Query() const { return query_; }
        void Restore() noexcept {
            if (!chunk_) return;
            fail_result_allocation = false;
            // The synchronous lookup has returned and no other thread can
            // touch this map. Preserve pre-repair lock/pin observations in the
            // caller; emergency cleanup on a failed assertion is not a pass.
            for (int outstanding = pins; outstanding > 0; --outstanding)
                __real_rinne_release_v14(watched_handle);
            watched_handle = 0;
            lock_->store(1, std::memory_order_relaxed);
            chunk_->bitmap = bitmap_;
            chunk_->elementCount = count_;
            level_.value_widths.swap(widths_);
            lock_->store(0, std::memory_order_release);
            chunk_ = nullptr;
        }
    private:
        TRLMap::LevelState& level_;
        std::shared_ptr<TRLMap::LevelStorage> storage_;
        std::vector<uint8_t> widths_;
        std::atomic<uint8_t>* lock_ = nullptr;
        Chunk* chunk_ = nullptr;
        std::array<uint8_t, kTrlChunkBitmapBytes> bitmap_{};
        uint32_t count_ = 0;
        uint64_t query_ = 0;
    };
};
}

namespace {
using Access = axiom::TRLMapReadFailureTestAccess;
void Require(bool okay, const char* why) { if (!okay) throw std::runtime_error(why); }
std::vector<axiom::TRLMap::LevelConfig> Layout() {
    axiom::TRLMap::LevelConfig level;
    level.bitSpacePower = std::max(10u, axiom::kTrlSlotsPerChunkLog2);
    level.lookaheadBits = 8;
    level.valueBits = 2;
    level.valueMin = 0; level.valueMax = 3;
    return {level};
}
void Insert(axiom::TRLMap& map) {
    uint64_t hash = 0;
    map.PutHashBatch(&hash, 1, 1);
    const auto values = map.GetByHash(hash);
    Require(values == std::vector<uint16_t>{1}, "healthy fixture route differs");
}
void Failure(Access::Damage damage, bool standalone, bool inline_result) {
    axiom::IoRetryContext owner, unrelated;
    unrelated.SetAbortOnInvariantViolation(true);
    axiom::TRLMap map(Layout(), 1, "", false, 0, 0, 0, {}, standalone ? nullptr : &owner);
    axiom::TRLMap independent(Layout(), 1, "", false, 0, 0, 0, {}, &unrelated);
    Insert(map); Insert(independent);
    Access::SavedChunk saved(map, damage);
    bool typed = false;
    {
        // A different current owner must never override the map's explicit
        // owner, including a standalone map whose owner is deliberately null.
        axiom::IoRetryScope ambient(&unrelated);
        try {
            if (inline_result) {
                axiom::TRLMap::ReadCandidates values;
                map.GetByHashInto(saved.Query(), values, 0);
            } else {
                (void)map.GetByHashInLevel(saved.Query(), 0);
            }
        }
        catch (const axiom::IoShutdownError& error) { typed = error.code().value() == EILSEQ; }
    }
    const bool unlocked = saved.Unlocked();
    const int retained_pins = pins;
    const size_t observed_pins = pin_calls;
    saved.Restore();
    Require(typed, "route invariant did not return typed EILSEQ");
    Require(unlocked && retained_pins == 0 && observed_pins == 1,
            "terminal read retained its exact chunk lock or entries pin");
    Require(unrelated.error() == 0 && !unrelated.closing(), "route failure poisoned another owner");
    Require(standalone ? owner.error() == 0 : owner.error() == EILSEQ && owner.closing(),
            "route failure was not bound to its explicit owner");
    Require(independent.GetByHash(0) == std::vector<uint16_t>{1}, "independent map stopped reading");
    Require(map.GetByHash(0) == std::vector<uint16_t>{1}, "fixture repair did not restore exact route");
}
void AllocationFailure() {
    axiom::IoRetryContext owner;
    axiom::TRLMap map(Layout(), 1, "", false, 0, 0, 0, {}, &owner);
    Insert(map);
    Access::SavedChunk saved(map, Access::Damage::None);
    allocation_failed = false;
    fail_result_allocation = true;
    bool failed = false;
    try { (void)map.GetByHash(0); }
    catch (const std::bad_alloc&) { failed = true; }
    fail_result_allocation = false;
    const bool unlocked = saved.Unlocked();
    const int retained_pins = pins;
    const size_t observed_pins = pin_calls;
    saved.Restore();
    Require(failed && allocation_failed, "result allocation refusal was not reached");
    Require(unlocked && retained_pins == 0 && observed_pins == 1,
            "allocation failure retained its exact chunk lock or entries pin");
    Require(owner.error() == 0 && !owner.closing(), "allocation-only failure became terminal corruption");
    Require(map.GetByHash(0) == std::vector<uint16_t>{1}, "next read failed after allocation refusal");
}
}
int main() {
    try {
        for (bool standalone : {false, true})
            for (auto damage : {Access::Damage::Empty, Access::Damage::ValueWidth, Access::Damage::MissingRun})
                for (bool inline_result : {false, true})
                    Failure(damage, standalone, inline_result);
        AllocationFailure();
        std::cout << "PASS routing read terminal ownership, independent owners and allocation unwind\n";
        return 0;
    } catch (const std::exception& error) {
        fail_result_allocation = false;
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
