#include "axiom/db.h"
#include "background_error_fixture.h"
#include "database.h"
#include "trl_map.h"
#include "wal_frame.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sys/mman.h>
#include <unwind.h>
#include <urcu/urcu-memb.h>

extern "C" void collector_frame() asm(
    "_ZN5axiom6TRLMap33CollectCompletedMigrationSegmentsEPNS0_14MigrationStateEPSt6vectorIPNS_5ChunkESaIS5_EE");

namespace axiom {
struct ShutdownTestPeer {
    struct State {
        uint64_t parents = 0, flips = 0, packed = 0, credit = 0;
        bool migrating = false, unlocked = true;
    };
    static constexpr unsigned SegmentBits() { return TRLMap::kChunkSegLog2; }
    static size_t SegmentBytes() { return sizeof(Chunk) * TRLMap::kChunksPerSeg; }
    static State Inspect(TRLMap& map, uint32_t li) {
        State state;
        std::unique_lock<std::shared_mutex> freeze(map.width_freeze_, std::try_to_lock);
        if (!freeze.owns_lock()) { state.unlocked = false; return state; }
        std::unique_lock<std::mutex> writer(map.widen_mutex_, std::try_to_lock);
        if (!writer.owns_lock()) { state.unlocked = false; return state; }
        const auto add = [&](const TRLMap::LevelState& level) {
            for (uint64_t i = 0; i < level.chunkCount; ++i) {
                state.unlocked &= level.storage->lock_bitmap[i].load() == 0;
                if (const auto* chunk = TRLMap::LoadLevelChunk(level, level.baseChunk + i))
                    state.packed += chunk->elementCount;
            }
        };
        const auto& level = map.layout_->levels[li]; add(level);
        if (const auto* migration = level.migration) {
            state.parents = migration->old_num_chunks;
            state.flips = migration->flips.load(); state.migrating = true;
            add(migration->staging_levels[li]);
        }
        state.credit = map.migration_credit_live_.load();
        return state;
    }
    static void* Segment(TRLMap& map, uint32_t li, size_t segment) {
        const auto& level = map.layout_->levels[li];
        const auto& storage = level.migration ? level.migration->old_storage : level.storage;
        if (segment >= storage->num_segs) throw std::runtime_error("fixture segment index is not real");
        return TRLMap::LoadChunkSegment(storage->chunk_segs, segment);
    }
    static bool SourceAuthority(TRLMap& map, uint32_t li, uint64_t local) {
        const auto* migration = map.layout_->levels[li].migration;
        return migration && local < migration->old_num_chunks && migration->old_chunk_valid[local].load();
    }
    static uint64_t Projected(TRLMap& map, uint32_t li) {
        const auto bits = map.layout_->levels[li].cfg.bitSpacePower;
        if (bits >= 60 || map.MinLiveKnownBits(li) <= bits)
            throw std::runtime_error("fixture has no witnessed quotient bit");
        return static_cast<uint64_t>(static_cast<double>(uint64_t{1} << bits) *
            TRLMap::kMemoryOptimalMaxFill) + 1;
    }
    static void CompleteLazyParents(TRLMap& map, uint32_t li) {
        if (!map.WidenLevelBitspace(li, true, true)) throw std::runtime_error("lazy publication refused");
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        const auto& layout = *map.layout_;
        const auto* migration = layout.levels[li].migration;
        for (uint64_t local = 0; local < migration->old_num_chunks; ++local)
            if (!map.MigrateLazyWidenParentWidthFrozen(layout, li, layout.levels[li].baseChunk + local, true))
                throw std::runtime_error("fixture did not retire actual lazy parent");
    }
    static void CompleteLazy(TRLMap& map, uint32_t li) {
        std::unique_lock<std::shared_mutex> freeze(map.width_freeze_);
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        map.CompleteLazyWidenMigrationLocked(map.layout_, li, nullptr, nullptr);
    }
    static void Reclaim(TRLMap& map) { (void)map.ReclaimCompletedMigrationSegments(); }
    static Database& Native(DB& db) { return *db.NativeForTesting(); }
    static TRLMap& Routes(DB& db) { return *Native(db).trl_map_; }
    static IoRetryContext& Context(DB& db) { return Native(db).shutdown_io_; }
    static void Pause(DB& db) {
        auto& native = Native(db);
        { std::lock_guard<std::mutex> lock(native.compacting_mutex_); native.manual_compaction_active_.store(true); }
        native.compaction_cv_.notify_all();
        std::unique_lock<std::mutex> lock(native.compaction_cv_mutex_);
        native.compaction_cv_.wait(lock, [&] { return native.CompactionQuiescent(); });
        lock.unlock(); native.trl_map_->StopLevelLoadWorkers();
    }
    static uint32_t NativeLevel(DB& db, uint64_t count) {
        auto& native = Native(db); auto& map = Routes(db);
        if (!native.manual_compaction_active_.load() || native.in_flight_compactions_.load() ||
            native.in_flight_flushes_.load() || native.active_compaction_work_.load() ||
            map.level_load_thread_.joinable() || !native.L0GenerationReadyOnDisk())
            throw std::runtime_error("native retirement source owners are not quiescent");
        uint32_t selected = UINT32_MAX;
        for (uint32_t li = 0; li < map.layout_->levels.size(); ++li) {
            if (!map.GetLevelPackedEntryCount(li)) continue;
            const auto& level = map.layout_->levels[li];
            if (selected != UINT32_MAX || map.GetLevelPackedEntryCount(li) != count ||
                level.migration || level.cfg.alt_width_active || level.chunkCount >= 16 * TRLMap::kChunksPerSeg)
                throw std::runtime_error("native fixture has no isolated final-collection transition");
            selected = li;
        }
        if (selected == UINT32_MAX) throw std::runtime_error("native fixture has no populated level");
        return selected;
    }
    static void NativeWiden(DB& db, uint32_t li, uint64_t projected) {
        auto& native = Native(db); IoRetryScope scope(&native.shutdown_io_);
        try {
            if (!Routes(db).EnsureLevelCapacity(li, projected)) throw std::runtime_error("native capacity refused");
        } catch (const IoShutdownError& error) {
            if (native.shutdown_io_.error() != error.code().value() || !native.shutdown_io_.closing())
                throw std::runtime_error("retirement allocation did not latch its native owner");
            native.NotifyShutdownIoFailure(); // all geometry/serial migration owners have unwound
            throw;
        }
    }
    static std::string Wal(DB& db) {
        auto& native = Native(db);
        std::lock_guard<std::mutex> lock(native.wal_mutex_); return native.current_wal_file_path_;
    }
    static bool Joined(DB& db) {
        const auto& native = Native(db);
        if (!native.shutdown_complete_.load() || native.in_flight_compactions_.load() ||
            native.in_flight_flushes_.load() || native.active_compaction_work_.load()) return false;
        for (const auto& thread : native.flush_threads_) if (thread.joinable()) return false;
        for (const auto& thread : native.compaction_threads_) if (thread.joinable()) return false;
        return !native.trl_map_->level_load_thread_.joinable() && !native.wal_drain_thread_.joinable() &&
            !native.wal_sync_thread_.joinable() && !native.wal_retire_thread_.joinable() &&
            !native.memtable_prepare_thread_.joinable();
    }
};
}

namespace {
using namespace axiom;
using Peer = ShutdownTestPeer;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
void NoMemory(const Status& status) {
    Require(status.IsIOError() && status.message() == std::error_code(ENOMEM, std::system_category()).message(),
        "retirement refusal lost concrete ENOMEM");
}
struct Fault {
    unsigned refuse;
    bool hold_reader = false;
    unsigned allocations = 0;
    std::atomic<unsigned> failures{0}, pins{0};
    std::atomic<bool> grace_entered{false};
    std::array<void*, 3> segments{};
    std::array<std::atomic<unsigned>, 3> frees{};
    std::mutex mutex;
    std::condition_variable changed;
    bool reader_start = false, reader_held = false, reader_release = false;
    void Release() {
        { std::lock_guard<std::mutex> lock(mutex); reader_release = true; }
        changed.notify_all();
    }
};
std::atomic<Fault*> observed{nullptr};
thread_local Fault* operation = nullptr;
thread_local unsigned local_pins = 0;
struct Observe {
    explicit Observe(Fault& fault) { Require(!observed.exchange(&fault), "overlapping retirement fixture"); }
    ~Observe() { observed = nullptr; }
};
struct Operation {
    explicit Operation(Fault& fault) { Require(!operation && !local_pins, "overlapping retirement invocation"); operation = &fault; }
    ~Operation() { operation = nullptr; }
};
bool InCollector() noexcept {
    bool found = false;
    _Unwind_Backtrace([](_Unwind_Context* context, void* opaque) {
        if (_Unwind_GetRegionStart(context) == reinterpret_cast<_Unwind_Ptr>(&collector_frame)) {
            *static_cast<bool*>(opaque) = true; return _URC_END_OF_STACK;
        }
        return _URC_NO_REASON;
    }, &found);
    return found;
}
void RcuReader(Fault& state) {
    std::unique_lock<std::mutex> lock(state.mutex);
    state.changed.wait(lock, [&] { return state.reader_start || state.reader_release; });
    if (state.reader_release) return;
    lock.unlock();
    urcu_memb_register_thread(); urcu_memb_read_lock();
    lock.lock(); state.reader_held = true; state.changed.notify_all();
    state.changed.wait(lock, [&] { return state.reader_release; });
    lock.unlock();
    urcu_memb_read_unlock(); urcu_memb_unregister_thread();
}
}

extern "C" void* __real__Znwm(size_t);
extern "C" void* __wrap__Znwm(size_t bytes) {
    if (auto* state = operation; state && !state->failures.load() && InCollector()) {
        ++state->allocations;
        // Enter after eager snapshot publication but before the first
        // reserve succeeds and transfers its old segment into victims.
        if (state->hold_reader && state->allocations == 1) {
            std::unique_lock<std::mutex> lock(state->mutex);
            state->reader_start = true; state->changed.notify_all();
            if (!state->changed.wait_for(lock, 10s, [&] { return state->reader_held || state->reader_release; }))
                throw std::runtime_error("real RCU reader did not enter before collection detached a segment");
            if (!state->reader_held) throw std::runtime_error("RCU reader was canceled before collection");
        }
        if (state->allocations == state->refuse) {
            ++state->failures;
            throw std::bad_alloc();
        }
    }
    return __real__Znwm(bytes);
}
extern "C" int __real_munmap(void*, size_t);
extern "C" int __wrap_munmap(void* address, size_t bytes) {
    const auto result = __real_munmap(address, bytes);
    if (auto* state = observed.load(); state && result == 0 && bytes == Peer::SegmentBytes())
        for (size_t i = 0; i < state->segments.size(); ++i)
            if (state->segments[i] == address) ++state->frees[i];
    return result;
}
extern "C" void __real_urcu_memb_synchronize_rcu();
extern "C" void __wrap_urcu_memb_synchronize_rcu() {
    if (auto* state = operation; state && state->hold_reader && state->failures.load())
        state->grace_entered = true;
    __real_urcu_memb_synchronize_rcu();
}
extern "C" void* __real_rinne_pin_and_translate_v14(uint64_t);
extern "C" void __real_rinne_release_v14(uint64_t);
extern "C" void* __wrap_rinne_pin_and_translate_v14(uint64_t handle) {
    auto* bytes = __real_rinne_pin_and_translate_v14(handle);
    if (operation) { ++local_pins; ++operation->pins; }
    return bytes;
}
extern "C" void __wrap_rinne_release_v14(uint64_t handle) {
    if (operation && local_pins) { --local_pins; --operation->pins; }
    __real_rinne_release_v14(handle);
}

namespace {
TRLMap::LevelConfig Level(unsigned bits, uint16_t first) {
    TRLMap::LevelConfig level;
    level.bitSpacePower = bits; level.lookaheadBits = 8;
    level.valueBits = 1; level.valueMin = first; level.valueMax = first + 1;
    return level;
}
using Model = std::map<uint64_t, std::vector<uint16_t>>;
std::vector<uint64_t> Populate(TRLMap& map, uint16_t value) {
    std::vector<uint64_t> hashes{UINT64_C(1), UINT64_C(1), UINT64_MAX, UINT64_MAX};
    map.NotifyBucketCreated(value); map.PutHashBatch(hashes.data(), hashes.size(), value);
    return hashes;
}
Model Read(TRLMap& map, const std::vector<uint64_t>& hashes) {
    Model result;
    for (auto hash : hashes) {
        auto values = map.GetByHash(hash); std::sort(values.begin(), values.end());
        Require(!values.empty(), "missing seed route"); result.emplace(hash, std::move(values));
    }
    return result;
}
void Owned(IoRetryContext& owner, IoRetryContext& unrelated, bool ownerless) {
    Require(!unrelated.error() && !unrelated.closing(), "collector refusal poisoned unrelated ambient owner");
    if (ownerless) Require(!owner.error(), "ownerless refusal changed an unbound context");
    else Require(owner.error() == ENOMEM && owner.Resume() == IoRetryContext::ResumeResult::kTerminal,
        "collector refusal did not preserve map-owned terminal ENOMEM");
}
void Final(bool ownerless) {
    IoRetryContext owner, unrelated; owner.SetAbortOnInvariantViolation(true);
    auto map = std::make_unique<TRLMap>(std::vector<TRLMap::LevelConfig>{Level(kTrlSlotsPerChunkLog2 + 2, 0)},
        1, "", false, 0, 0, 0, DiagnosticContext{}, ownerless ? nullptr : &owner);
    const auto hashes = Populate(*map, 0); const auto model = Read(*map, hashes);
    const auto projected = Peer::Projected(*map, 0);
    Fault state{1}; state.segments[0] = Peer::Segment(*map, 0, 0);
    Require(state.segments[0], "final fixture has no old skeleton"); Observe observe(state);
    int error = 0;
    { IoRetryScope ambient(&unrelated); Operation action(state);
      try { Require(map->EnsureLevelCapacity(0, projected), "final fixture did not enter eager transition"); }
      catch (const IoShutdownError& failure) { error = failure.code().value(); } }
    Require(error == ENOMEM && state.failures == 1 && state.allocations == 1 && state.pins == 0,
        "final fixture missed actual vector reserve failure");
    Owned(owner, unrelated, ownerless);
    const auto after = Peer::Inspect(*map, 0);
    Require(after.migrating && after.flips == after.parents && after.unlocked && after.credit == 0 &&
        after.packed == hashes.size() && map->GetLevelPackedEntryCount(0) == hashes.size() &&
        Peer::Segment(*map, 0, 0) == state.segments[0] && state.frees[0] == 0 && Read(*map, hashes) == model,
        "failed final collection lost attached skeleton or completed successor authority");
    map.reset(); Require(state.frees[0] == 1, "terminal final snapshot did not retire its old skeleton exactly once");
}
void Periodic() {
    IoRetryContext owner, unrelated;
    // The real periodic caller runs every 16 physical segments. Keep that
    // production cadence unchanged and sparsely populate all 32 segments so
    // the first collection has retired and still-authoritative parents.
    constexpr unsigned bits = kTrlSlotsPerChunkLog2 + Peer::SegmentBits() + 5;
    const auto deep_level = Level(bits, 2);
    auto prefix_level = Level(kTrlSlotsPerChunkLog2 + 2, 0);
    // Initial levels share K even though the prefix has far fewer slots.
    // Derive its lookahead without changing either physical segment count.
    prefix_level.lookaheadBits = static_cast<uint8_t>(deep_level.bitSpacePower +
        deep_level.lookaheadBits - prefix_level.bitSpacePower);
    auto map = std::make_unique<TRLMap>(std::vector<TRLMap::LevelConfig>{
        prefix_level, deep_level}, 1, "", false, 0, 0, 0, DiagnosticContext{}, &owner);
    auto hashes = Populate(*map, 0);
    const auto prior_count = hashes.size();
    std::vector<uint64_t> deep;
    for (uint64_t segment = 0; segment < 32; ++segment) {
        const uint64_t slot = (segment << (Peer::SegmentBits() + kTrlSlotsPerChunkLog2)) + 3;
        deep.push_back(slot << (64 - bits));
    }
    map->NotifyBucketCreated(2); map->PutHashBatch(deep.data(), deep.size(), 2);
    hashes.insert(hashes.end(), deep.begin(), deep.end());
    for (size_t segment = 0; segment < 32; ++segment)
        Require(Peer::Segment(*map, 1, segment), "periodic fixture did not attach every sparse source segment");
    const auto model = Read(*map, hashes);
    Peer::CompleteLazyParents(*map, 0);
    const auto projected = Peer::Projected(*map, 1);
    Fault state{2, true};
    state.segments = {Peer::Segment(*map, 0, 0), Peer::Segment(*map, 1, 0), Peer::Segment(*map, 1, 31)};
    Require(state.segments[0] && state.segments[1] && state.segments[2], "periodic fixture has no real sparse source segments");
    Observe observe(state);
    std::thread reader([&] { RcuReader(state); });
    std::future<int> action;
    struct Join {
        Fault& state; std::thread& reader; std::future<int>& action;
        ~Join() { state.Release(); if (reader.joinable()) reader.join(); if (action.valid()) action.wait(); }
    } join{state, reader, action};
    action = std::async(std::launch::async, [&] {
        IoRetryScope ambient(&unrelated); Operation invocation(state);
        try { Require(map->EnsureLevelCapacity(1, projected), "periodic eager transition was refused"); }
        catch (const IoShutdownError& failure) { return failure.code().value(); }
        return 0;
    });
    background_fixture::Wait([&] { return state.grace_entered.load(); }, "failed collection never reached actual RCU grace wait");
    Require(state.frees[0] == 0 && action.wait_for(0s) != std::future_status::ready,
        "detached prefix freed or operation returned before its real RCU reader drained");
    state.Release(); reader.join();
    Require(action.wait_for(10s) == std::future_status::ready && action.get() == ENOMEM &&
        state.failures == 1 && state.allocations == 2 && state.pins == 0,
        "periodic fixture missed real second reserve failure or failed to join");
    Owned(owner, unrelated, false);
    const auto prior = Peer::Inspect(*map, 0), after = Peer::Inspect(*map, 1);
    Require(prior.migrating && prior.unlocked && prior.packed == prior_count &&
        after.migrating && after.unlocked && after.credit == 0 && after.flips * 2 == after.parents &&
        after.packed == deep.size() && map->GetLevelPackedEntryCount(0) == prior_count &&
        map->GetLevelPackedEntryCount(1) == deep.size() && Peer::SourceAuthority(*map, 1, 0) &&
        !Peer::SourceAuthority(*map, 1, after.parents - 1) &&
        Peer::Segment(*map, 0, 0) == nullptr && state.frees[0] == 1 &&
        Peer::Segment(*map, 1, 0) == state.segments[1] && state.frees[1] == 0 &&
        Peer::Segment(*map, 1, 31) == state.segments[2] && state.frees[2] == 0 && Read(*map, hashes) == model,
        "failed periodic collection changed prefix ownership or mixed routing authority");
    map.reset();
    for (const auto& frees : state.frees) Require(frees == 1, "periodic terminal destruction lost or re-freed an old segment");
}
void Lazy(bool final) {
    IoRetryContext owner;
    std::vector<TRLMap::LevelConfig> levels{Level(kTrlSlotsPerChunkLog2 + 2, 0)};
    if (!final) levels.push_back(Level(kTrlSlotsPerChunkLog2 + 2, 2));
    auto map = std::make_unique<TRLMap>(levels, 1, "", false, 0, 0, 0, DiagnosticContext{}, &owner);
    const auto hashes = Populate(*map, 0); if (!final) (void)Populate(*map, 2);
    const auto model = Read(*map, hashes);
    Peer::CompleteLazyParents(*map, 0); if (!final) Peer::CompleteLazyParents(*map, 1);
    Fault state{final ? 1u : 2u}; state.segments[0] = Peer::Segment(*map, 0, 0);
    if (!final) state.segments[1] = Peer::Segment(*map, 1, 0);
    Observe observe(state);
    bool refused = false;
    { Operation action(state); try { if (final) Peer::CompleteLazy(*map, 0); else Peer::Reclaim(*map); }
      catch (const std::bad_alloc&) { refused = true; } }
    Require(refused && state.failures == 1 && !owner.error() && !owner.closing() &&
        Peer::Inspect(*map, 0).unlocked && state.pins == 0 && Read(*map, hashes) == model,
        "lazy collector refusal lost its safe retry contract");
    Require(final ? (state.frees[0] == 0 && Peer::Segment(*map, 0, 0) == state.segments[0]) :
        (state.frees[0] == 1 && Peer::Segment(*map, 0, 0) == nullptr && state.frees[1] == 0 &&
            Peer::Segment(*map, 1, 0) == state.segments[1]), "lazy failed collection lost detached/attached ownership");
    Peer::CompleteLazy(*map, 0); if (!final) Peer::CompleteLazy(*map, 1);
    Require(!Peer::Inspect(*map, 0).migrating && Peer::Inspect(*map, 0).credit == 0 && Read(*map, hashes) == model && !owner.error(),
        "lazy retry failed to promote exact successor authority");
    map.reset(); Require(state.frees[0] == 1 && (final || state.frees[1] == 1), "lazy retry double-retired a segment");
}
std::vector<uint8_t> Bytes(const fs::path& path) {
    std::ifstream input(path, std::ios::binary); Require(bool(input), "cannot read native recovery authority");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
struct NativeDrain {
    std::unique_ptr<DB>& db;
    ~NativeDrain() { if (db) { db->BeginShutdown(); (void)db->Close(); db.reset(); } }
};
void Native(const fs::path& path) {
    std::unique_ptr<DB> db, independent;
    const auto options = background_fixture::Options();
    Ok(DB::Open(options, path.string(), &db)); NativeDrain outer{db};
    Ok(DB::Open(options, path.string() + "-independent", &independent)); Peer::Pause(*db);
    std::map<std::string, std::string> model;
    unsigned index = 0;
    for (unsigned count : {208u, 48u}) {
        for (unsigned item = 0; item < count; ++item, ++index) {
            const auto key = "key-" + std::to_string(index), value = "value-" + std::to_string(index);
            Ok(db->Put({}, key, value)); model[key] = value;
        }
        Ok(db->Flush());
    }
    const auto li = Peer::NativeLevel(*db, model.size()); auto& map = Peer::Routes(*db);
    const auto projected = Peer::Projected(map, li);
    Ok(db->Put({}, "wal-retained", "acknowledged")); model["wal-retained"] = "acknowledged"; Ok(db->SyncWAL());
    std::map<fs::path, std::vector<uint8_t>> sources;
    for (const auto& file : fs::directory_iterator(path))
        if (file.path().extension() == ".sst" || file.path().extension() == ".trl") sources.emplace(file.path(), Bytes(file.path()));
    Require(!sources.empty(), "native retirement fixture has no durable sources");
    const auto wal = Peer::Wal(*db); const auto wal_before = Bytes(wal);
    Require(wal_before.size() > wal_frame::kPage, "native retirement fixture has no acknowledged WAL frame");
    {
        Fault state{1}; state.segments[0] = Peer::Segment(map, li, 0);
        Require(state.segments[0], "native retirement fixture has no old skeleton");
        Observe observe(state); NativeDrain joined{db};
        int error = 0;
        { Operation action(state); try { Peer::NativeWiden(*db, li, projected); }
          catch (const IoShutdownError& failure) { error = failure.code().value(); } }
        const auto after = Peer::Inspect(map, li);
        Require(error == ENOMEM && state.failures == 1 && after.migrating && after.flips == after.parents &&
            after.unlocked && after.credit == 0 && after.packed + 1 == model.size() && state.pins == 0 &&
            state.frees[0] == 0 && Peer::Segment(map, li, 0) == state.segments[0],
            "direct native final reserve failure lost completed routing authority");
        NoMemory(db->Resume()); NoMemory(db->Put({}, "refused", "never"));
        Ok(independent->Put({}, "healthy", "independent")); Ok(independent->SyncWAL());
        NoMemory(db->Close()); Require(Peer::Joined(*db), "native retirement Close left borrowers alive");
        for (const auto& [file, bytes] : sources) Require(Bytes(file) == bytes, "retirement Close changed source bytes");
        const auto wal_after = Bytes(wal);
        Require(wal_after.size() >= wal_before.size() && std::equal(wal_before.begin(), wal_before.end(), wal_after.begin()),
            "retirement Close changed acknowledged WAL authority");
        db.reset(); Require(state.frees[0] == 1, "native terminal retirement did not free attached old skeleton once");
        for (const auto& [file, bytes] : sources) Require(Bytes(file) == bytes, "terminal retirement changed durable sources");
    }
    Ok(DB::Open(options, path.string(), &db));
    for (const auto& [key, expected] : model) {
        std::vector<uint8_t> value; Ok(db->Get({}, key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "native retirement recovery lost acknowledged value");
    }
    std::map<std::string, std::string> actual;
    auto iterator = db->NewIterator();
    for (iterator->SeekToFirst(); iterator->Valid(); iterator->Next()) actual.emplace(iterator->key().ToString(), iterator->value().ToString());
    Ok(iterator->status()); Require(actual == model, "native retirement full recovery model differs");
    iterator.reset(); Ok(db->Close()); Ok(independent->Close());
}
}

int main(int argc, char** argv) {
    char pattern[] = "/tmp/axiom-retirement-failure-XXXXXX";
    const char* directory = ::mkdtemp(pattern); if (!directory) return 2;
    try {
        Require(argc <= 2, "unexpected fixture arguments");
        const std::string mode = argc == 2 ? argv[1] : "--all";
        Require(mode == "--all" || mode == "--final" || mode == "--periodic" || mode == "--lazy" || mode == "--native",
            "unknown retirement fixture mode");
        (void)InCollector();
        if (mode == "--all" || mode == "--final") { Final(false); Final(true); }
        if (mode == "--all" || mode == "--periodic") Periodic();
        if (mode == "--all" || mode == "--lazy") { Lazy(true); Lazy(false); }
        if (mode == "--all" || mode == "--native") Native(fs::path(directory) / "db");
        fs::remove_all(directory);
        std::cout << "PASS migration retirement allocation ownership, RCU drain, lazy retry and direct native recovery " << mode << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << directory << '\n'; return 1;
    }
}
