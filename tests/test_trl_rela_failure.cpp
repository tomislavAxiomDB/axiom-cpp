#include "axiom/db.h"
#include "axiom/write_batch.h"
#include "background_error_fixture.h"
#include "compaction_route_pipeline.h"
#include "database.h"
#include "trl_map.h"
#include "wal_frame.h"

#include <algorithm>
#include <array>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sys/mman.h>
#include <unwind.h>

namespace axiom {
struct ShutdownTestPeer {
    struct State { uint64_t flips = 0, packed = 0; bool migrating = false, unlocked = true; };
    // The allocator wrapper calls this only from an owned width-repack worker.
    // That invocation retains the exclusive width/widen locks, so layout and
    // migration identity cannot change; only the atomic flip count advances.
    static bool WidthMigration(TRLMap& map) {
        for (const auto& level : map.layout_->levels)
            if (level.migration && !level.migration->lazy_regeneration_widen) return true;
        return false;
    }
    static uint64_t Flips(TRLMap& map) {
        uint64_t flips = 0;
        for (const auto& level : map.layout_->levels)
            if (level.migration) flips += level.migration->flips.load(std::memory_order_acquire);
        return flips;
    }
    // Called only after the migration invocation/governor has joined.
    static State Inspect(TRLMap& map) {
        State state;
        const auto add = [&](const TRLMap::LevelState& level) {
            for (uint64_t i = 0; i < level.chunkCount; ++i) {
                state.unlocked &= level.storage->lock_bitmap[i].load() == 0;
                if (auto* chunk = TRLMap::LoadLevelChunk(level, level.baseChunk + i)) state.packed += chunk->elementCount;
            }
        };
        for (const auto& level : map.layout_->levels) {
            add(level);
            if (!level.migration) continue;
            state.migrating = true;
            state.flips += level.migration->flips.load();
            add(level.migration->staging_levels[level.migration->modified_level]);
        }
        return state;
    }
    static void Rela(TRLMap& map) {
        if (!map.RelaLevelBitspace(0, 7, true)) throw std::runtime_error("width fixture refused its prepared transition");
    }
    static std::array<void*, 2> CompletedLazySegments(TRLMap& map) {
        for (uint32_t li = 0; li < 2; ++li)
            if (!map.WidenLevelBitspace(li, true, true)) throw std::runtime_error("collector fixture did not publish both migrations");
        auto freeze = map.AcquireSweepWidthFreeze();
        std::lock_guard<std::mutex> writer(map.widen_mutex_);
        const auto& layout = *map.layout_;
        std::array<void*, 2> result{};
        for (uint32_t li = 0; li < 2; ++li) {
            const auto& level = layout.levels[li];
            for (uint64_t local = 0; local < level.chunkCount; ++local)
                if (!map.MigrateLazyWidenParentWidthFrozen(layout, li, level.baseChunk + local, true))
                    throw std::runtime_error("collector fixture did not flip a real lazy parent");
            const auto* migration = level.migration;
            if (migration->old_num_segments != 1 || migration->old_segment_remaining[0].load() != 0)
                throw std::runtime_error("collector fixture has no completely retired source segment");
            result[li] = TRLMap::LoadChunkSegment(migration->old_storage->chunk_segs, 0);
            if (!result[li]) throw std::runtime_error("collector fixture source segment was already detached");
        }
        return result;
    }
    static size_t SegmentBytes() { return sizeof(Chunk) * TRLMap::kChunksPerSeg; }
    static size_t Reclaim(TRLMap& map) { return map.ReclaimCompletedMigrationSegments(); }
    static bool Attached(TRLMap& map, uint32_t li) {
        return TRLMap::LoadChunkSegment(map.layout_->levels[li].migration->old_storage->chunk_segs, 0) != nullptr;
    }
    static uint64_t Credit(TRLMap& map) { return map.migration_credit_live_.load(); }
    static Database& Native(DB& db) { return *db.NativeForTesting(); }
    static TRLMap& Routes(DB& db) { return *Native(db).trl_map_; }
    static IoRetryContext& Context(DB& db) { return Native(db).shutdown_io_; }
    static void Pause(DB& db, bool pause) {
        auto& native = Native(db);
        { std::lock_guard<std::mutex> lock(native.compacting_mutex_); native.manual_compaction_active_.store(pause); }
        native.compaction_cv_.notify_all();
        if (pause) {
            std::unique_lock<std::mutex> lock(native.compaction_cv_mutex_);
            native.compaction_cv_.wait(lock, [&] { return native.CompactionQuiescent(); });
            native.trl_map_->StopLevelLoadWorkers();
        }
    }
    static void RestartGovernor(DB& db) {
        auto& n = Native(db);
        n.trl_map_->StartLevelLoadWorkers(n.config_.trlmap_widen_fill_ratio,
            std::chrono::milliseconds(n.config_.trlmap_widen_poll_ms),
            n.config_.trlmap_narrow_fill_ratio, n.config_.trlmap_governor_fpr,
            [&n] { return n.GetFlushQueueSize() == 0 && n.CompactionQuiescent(); },
            [&n] { n.NotifyShutdownIoFailure(); });
    }
    static bool HasNativeWidthWork(DB& db, uint64_t expected_entries) {
        auto& map = Routes(db);
        // Stop joins and resets its request flag; thread ownership is the
        // stable proof that no governor can change this inspected layout.
        const bool stopped = !map.level_load_thread_.joinable();
        const auto frozen = map.action_freeze_mask_.load();
        std::cerr << "[rela-fixture-target] stopped=" << stopped << " frozen=" << frozen
                  << " expected=" << expected_entries << " distinct=" << map.GetDistinctHashEstimate() << '\n';
        bool valid = stopped && frozen == 0;
        const auto levels = map.GetLevelLayout();
        size_t populated = 0;
        for (uint32_t li = 0; li < levels.size(); ++li) {
            const auto entries = map.GetLevelPackedEntryCount(li);
            if (entries == 0) continue;
            ++populated;
            const auto& cfg = levels[li].cfg;
            const auto target_k = map.ContractKeffForLevel(li, entries);
            const auto optimal_bsp = TRLMap::MemoryOptimalBitSpacePower(entries, target_k);
            const bool migrating = map.layout_->levels[li].migration != nullptr;
            std::cerr << "[rela-fixture-target] level=" << li << " entries=" << entries
                      << " bsp=" << unsigned(cfg.bitSpacePower) << " la=" << unsigned(cfg.lookaheadBits)
                      << " value_bits=" << unsigned(cfg.valueBits) << " target_k=" << target_k
                      << " optimal_bsp=" << unsigned(optimal_bsp) << " migrating=" << migrating << '\n';
            if (entries != expected_entries || cfg.valueBits == 0 ||
                migrating || optimal_bsp != cfg.bitSpacePower ||
                target_k <= cfg.bitSpacePower || target_k - cfg.bitSpacePower == cfg.lookaheadBits)
                valid = false;
        }
        return valid && populated == 1;
    }
    static auto HoldActive(DB& db) {
        auto& n = Native(db); return Database::ActiveSetLock(n.shutdown_io_, n.active_set_mutex_);
    }
    static void SealActive(DB& db) {
        auto* active = Native(db).active_memtable_set_.load(std::memory_order_acquire);
        if (!active || !active->GetSequenceRange()) throw std::runtime_error("missing active seed");
        active->Lock();
    }
    static bool Notified(DB& db) {
        auto& n = Native(db); return n.shutdown_flag_.load() && n.RoutingStateRequiresReopen();
    }
    static std::string Wal(DB& db) {
        auto& n = Native(db);
        std::lock_guard<std::mutex> lock(n.wal_mutex_);
        return n.current_wal_file_path_;
    }
    static bool Joined(DB& db) {
        const auto& n = Native(db);
        if (!n.shutdown_complete_.load() || n.in_flight_flushes_.load() || n.in_flight_compactions_.load()) return false;
        for (const auto& t : n.flush_threads_) if (t.joinable()) return false;
        for (const auto& t : n.compaction_threads_) if (t.joinable()) return false;
        return !n.trl_map_->level_load_thread_.joinable() && !n.wal_drain_thread_.joinable() &&
            !n.wal_sync_thread_.joinable() && !n.wal_retire_thread_.joinable() && !n.memtable_prepare_thread_.joinable();
    }
};
}
namespace {
using namespace axiom;
using Peer = ShutdownTestPeer;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
void Require(bool condition, const char* why) { if (!condition) throw std::runtime_error(why); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
void NoMemory(const Status& status) {
    Require(status.IsIOError() && status.message() == std::error_code(ENOMEM, std::system_category()).message(),
            "width migration lost its concrete ENOMEM");
}
struct Fault {
    TRLMap& map;
    IoRetryContext& owner;
    const bool parallel, native;
    std::atomic<unsigned> allocations{0}, refusals{0}, waits{0};
    std::atomic<int> pins{0};
    std::atomic<uint64_t> flips_at_failure{0};
    std::mutex mutex;
    std::condition_variable changed;
    bool held = false, released = false;
    Fault(TRLMap& routes, IoRetryContext& context, bool split, bool database = false)
        : map(routes), owner(context), parallel(split), native(database) {}
    void Release() {
        { std::lock_guard<std::mutex> lock(mutex); released = true; }
        changed.notify_all();
    }
    static int Hook(void* opaque, const char* event) noexcept {
        auto& self = *static_cast<Fault*>(opaque);
        if (!std::strcmp(event, "background-active-admission-wait")) ++self.waits;
        return 0;
    }
};
std::atomic<Fault*> fault{nullptr};
thread_local unsigned tracked_pins = 0;
struct Observe {
    explicit Observe(Fault& state) { Require(!fault.exchange(&state), "overlapping width fixture"); }
    ~Observe() { fault = nullptr; }
};
struct CollectorFault {
    std::array<std::atomic<void*>, 2> segments{};
    std::array<std::atomic<unsigned>, 2> frees{};
    std::atomic<size_t> bytes{0};
    std::atomic<bool> armed{false};
    unsigned allocations = 0, failures = 0;
};
std::atomic<CollectorFault*> collector_fault{nullptr};
}
// Match the actual allocation caller, independently of the new worker context
// binding, so the identical fixture can target the old implementation too.
// This declaration is an address-only Linux/GCC ABI check, never a call.
extern "C" void rela_frame() asm(
    "_ZN5axiom6TRLMap15ReLaRepackChunkERNS0_6LayoutERNS0_14MigrationStateEmm");
extern "C" void collector_frame() asm(
    "_ZN5axiom6TRLMap33CollectCompletedMigrationSegmentsEPNS0_14MigrationStateEPSt6vectorIPNS_5ChunkESaIS5_EE");
namespace {
bool InFrame(void (*frame)()) noexcept {
    struct Search { void (*frame)(); bool found = false; } search{frame};
    _Unwind_Backtrace([](_Unwind_Context* context, void* opaque) {
        auto& result = *static_cast<Search*>(opaque);
        if (_Unwind_GetRegionStart(context) == reinterpret_cast<_Unwind_Ptr>(result.frame)) {
            result.found = true; return _URC_END_OF_STACK;
        }
        return _URC_NO_REASON;
    }, &search);
    return search.found;
}
bool InRelaFrame() noexcept { return InFrame(&rela_frame); }
}
extern "C" void* __real__Znwm(std::size_t);
extern "C" void* __wrap__Znwm(std::size_t bytes) {
    if (auto* state = collector_fault.load(); state && state->armed && InFrame(&collector_frame)) {
        if (++state->allocations == 2) {
            ++state->failures;
            throw std::bad_alloc();
        }
    }
    return __real__Znwm(bytes);
}
extern "C" int __real_munmap(void*, size_t);
extern "C" int __wrap_munmap(void* address, size_t bytes) {
    const int result = __real_munmap(address, bytes);
    if (auto* state = collector_fault.load(); state && result == 0 && bytes == state->bytes)
        for (size_t i = 0; i < state->segments.size(); ++i)
            if (address == state->segments[i].load()) ++state->frees[i];
    return result;
}
extern "C" uint64_t __real_rinne_halloc(size_t);
extern "C" void* __real_rinne_pin_and_translate_v14(uint64_t);
extern "C" void __real_rinne_release_v14(uint64_t);
extern "C" uint64_t __wrap_rinne_halloc(size_t bytes) {
    auto* current = fault.load(std::memory_order_acquire);
    if (!current || !InRelaFrame() || !Peer::WidthMigration(current->map))
        return __real_rinne_halloc(bytes);
    const unsigned ordinal = current->allocations.fetch_add(1);
    if (current->parallel && ordinal == 1) {
        std::unique_lock<std::mutex> lock(current->mutex);
        current->held = true; current->changed.notify_all();
        current->changed.wait(lock, [&] { return current->released; });
    }
    const unsigned failed_ordinal = current->native ? 0 : current->parallel ? 2 : 1;
    if (ordinal == failed_ordinal) {
        current->flips_at_failure = Peer::Flips(current->map);
        ++current->refusals;
        return 0;
    }
    return __real_rinne_halloc(bytes);
}
extern "C" void* __wrap_rinne_pin_and_translate_v14(uint64_t handle) {
    auto* result = __real_rinne_pin_and_translate_v14(handle);
    if (auto* current = fault.load(); current && current_io_retry_context == &current->owner) {
        ++tracked_pins; ++current->pins;
    }
    return result;
}
extern "C" void __wrap_rinne_release_v14(uint64_t handle) {
    if (auto* current = fault.load(); current && tracked_pins) { --tracked_pins; --current->pins; }
    __real_rinne_release_v14(handle);
}
namespace {
uint64_t Hash(uint64_t chunk, unsigned bits) { return (chunk * kTrlSlotsPerChunk + 3) << (64 - bits); }
void Collector() {
    IoRetryContext owner;
    CollectorFault state;
    struct ObserveCollector {
        explicit ObserveCollector(CollectorFault& value) { Require(!collector_fault.exchange(&value), "overlapping collector fixture"); }
        ~ObserveCollector() { collector_fault = nullptr; }
    } observe(state);
    {
        const unsigned bits = kTrlSlotsPerChunkLog2 + 2;
        std::vector<TRLMap::LevelConfig> levels(2);
        for (unsigned li = 0; li < 2; ++li) {
            levels[li].bitSpacePower = bits;
            levels[li].lookaheadBits = 8;
            levels[li].valueBits = 1;
            levels[li].valueMin = 2 * li;
            levels[li].valueMax = 2 * li + 1;
        }
        TRLMap map(levels, 1, "", false, 0, 0, 0, {}, &owner);
        map.SetInsertDeltaCap(0);
        std::vector<uint64_t> hashes{Hash(0, bits), Hash(1, bits)};
        for (unsigned li = 0; li < 2; ++li) {
            map.NotifyBucketCreated(2 * li);
            map.PutHashBatch(hashes.data(), hashes.size(), 2 * li);
        }
        const auto segments = Peer::CompletedLazySegments(map);
        for (size_t i = 0; i < segments.size(); ++i) state.segments[i] = segments[i];
        state.bytes = Peer::SegmentBytes();
        (void)InFrame(&collector_frame);
        state.armed = true;
        bool rejected = false;
        try { (void)Peer::Reclaim(map); } catch (const std::bad_alloc&) { rejected = true; }
        state.armed = false;
        Require(rejected && state.allocations == 2 && state.failures == 1,
                "collector fixture did not refuse the second real retirement reserve");
        Require(state.frees[0] == 1 && state.frees[1] == 0 && !Peer::Attached(map, 0) && Peer::Attached(map, 1),
                "collector lost earlier detached segment on reserve refusal");
        Require(Peer::Reclaim(map) == 1 && Peer::Reclaim(map) == 0 && state.frees[0] == 1 && state.frees[1] == 1,
                "collector retry did not retire exactly the remaining attached owner");
        Require(!owner.error() && !owner.closing() && Peer::Credit(map) == 0,
                "collector changed lazy retry policy or retained migration credit");
        for (auto hash : hashes) {
            const auto routes = map.GetByHash(hash);
            Require(std::find(routes.begin(), routes.end(), 0) != routes.end() &&
                    std::find(routes.begin(), routes.end(), 2) != routes.end(), "collector failure lost a published route");
        }
        const auto after = Peer::Inspect(map);
        Require(after.unlocked && after.packed == 4 && map.GetLevelPackedEntryCount(0) == 2 &&
                map.GetLevelPackedEntryCount(1) == 2, "collector changed exact published model/counts");
    }
    Require(state.frees[0] == 1 && state.frees[1] == 1, "collector destruction double-retired a detached segment");
}
void Direct(bool parallel) {
    IoRetryContext owner, unrelated;
    owner.SetAbortOnInvariantViolation(true); unrelated.SetAbortOnInvariantViolation(true);
    const unsigned bits = kTrlSlotsPerChunkLog2 + (parallel ? 13 : 2);
    TRLMap map(uint64_t{1} << bits, 8, 2, 1, "", false, 0, 0, 0, {}, &owner);
    map.SetInsertDeltaCap(0); map.NotifyBucketCreated(1);
    std::vector<uint64_t> hashes = parallel
        ? std::vector<uint64_t>{Hash(0, bits), Hash(1, bits), Hash(4096, bits), Hash(4097, bits)}
        : std::vector<uint64_t>{Hash(0, bits), Hash(1, bits)};
    map.PutHashBatch(hashes.data(), hashes.size(), 1);
    CompactionRoutePipeline pipeline(2);
    if (parallel) map.SetMigrationRoutePipeline(&pipeline);
    struct Detach { TRLMap& map; ~Detach() { map.SetMigrationRoutePipeline(nullptr); } } detach{map};
    Fault state(map, owner, parallel);
    (void)InRelaFrame(); // resolve unwind machinery before arming allocation refusal
    Observe observe(state);
    auto action = std::async(std::launch::async, [&] {
        IoRetryScope ambient(&unrelated);
        try { Peer::Rela(map); } catch (const IoShutdownError& failure) { return failure.code().value(); }
        return 0;
    });
    struct Drain {
        Fault& state; std::future<int>& action;
        ~Drain() { state.Release(); if (action.valid()) action.wait(); }
    } drain{state, action};
    background_fixture::Wait([&] { return owner.error() == ENOMEM; }, "actual replacement allocation did not terminalize its owner");
    if (parallel) {
        background_fixture::Wait([&] {
            std::lock_guard<std::mutex> lock(state.mutex); return state.held;
        }, "accepted width sibling did not enter its allocation hold");
        { std::lock_guard<std::mutex> lock(state.mutex); Require(state.held && !state.released, "no accepted width sibling was held"); }
        Require(action.wait_for(0s) != std::future_status::ready, "width repack returned before accepted sibling joined");
    }
    state.Release();
    Require(action.wait_for(10s) == std::future_status::ready && action.get() == ENOMEM,
            "width refusal did not join and report ENOMEM");
    Require(state.refusals == 1 && state.flips_at_failure > 0 && state.pins == 0,
            "fixture did not fail after a completed authority flip or retained pins");
    Require(!unrelated.error() && !unrelated.closing(), "width failure poisoned unrelated ambient owner");
    const auto after = Peer::Inspect(map);
    Require(after.migrating && after.flips > 0 && after.unlocked && after.packed == hashes.size() &&
            map.GetLevelPackedEntryCount(0) == hashes.size(), "terminal width failure lost mixed routing ownership");
    Require(pipeline.GetRouteMemoryStats().map_transient_reserved_live_bytes == 0,
            "joined width failure retained transient credit");
    for (auto hash : hashes) {
        const auto found = map.GetByHash(hash);
        Require(std::find(found.begin(), found.end(), 1) != found.end(), "terminal mixed snapshot dropped a route");
    }
}
using Model = std::map<std::string, std::string>;
std::vector<uint8_t> Bytes(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    Require(bool(input), "cannot read governor recovery authority");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
void Check(DB& db, const Model& model) {
    for (const auto& [key, expected] : model) {
        std::vector<uint8_t> value; Ok(db.Get({}, key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "governor recovery lost acknowledged data");
    }
    Model found;
    auto iterator = db.NewIterator();
    for (iterator->SeekToFirst(); iterator->Valid(); iterator->Next()) found.emplace(iterator->key().ToString(), iterator->value().ToString());
    Ok(iterator->status()); Require(found == model, "governor recovery iterator model differs");
}
void Native(const fs::path& path) {
    std::unique_ptr<DB> db, independent;
    Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    Ok(DB::Open(background_fixture::Options(), (path.string() + "-independent"), &independent));
    Peer::Pause(*db, true); Peer::Pause(*independent, true);
    Model model;
    // Preserve the same 256 distinct keys, partitioned to create width work
    // without quotient work. With the existing 24-byte Rinne handle, the
    // one-to-two-chunk cost crossover is 8*(24+1)=200 entries; first-birth
    // K12 supports floor(-log1p(-.05)*2^12)=210. Thus 208 entries birth
    // bsp11/la1. The final 256-key contract is K13 at the same optimal bsp11,
    // requiring a real governor ReLa to la2, checked below before faulting.
    unsigned i = 0;
    for (const unsigned count : {208u, 48u}) {
        for (unsigned item = 0; item < count; ++item, ++i) {
            const auto key = "key-" + std::to_string(i), value = "value-" + std::to_string(i);
            Ok(db->Put({}, key, value)); model[key] = value;
        }
        Ok(db->Flush());
    }
    Require(Peer::HasNativeWidthWork(*db, model.size()),
            "governor fixture has no real width-only contract change");
    Ok(db->Put({}, "wal-retained", "acknowledged"));
    model["wal-retained"] = "acknowledged"; Ok(db->SyncWAL());
    std::map<fs::path, std::vector<uint8_t>> sources;
    for (const auto& file : fs::directory_iterator(path))
        if (file.path().extension() == ".sst") sources.emplace(file.path(), Bytes(file.path()));
    Require(!sources.empty(), "governor fixture has no durable source authority");
    const auto wal = Peer::Wal(*db); const auto wal_before = Bytes(wal);
    Require(wal_before.size() > wal_frame::kPage, "governor fixture has no retained acknowledged WAL frame");
    {
    Fault state(Peer::Routes(*db), Peer::Context(*db), false, true);
    // This outer guard also covers setup rejection before the active-owner /
    // future drain below exists; callback storage outlives joined Close.
    struct CallbackDrain {
        DB& db;
        ~CallbackDrain() {
            db.BeginShutdown(); (void)db.Close();
            Peer::Context(db).SetTestFault(nullptr, nullptr);
        }
    } callback_drain{*db};
    Peer::Context(*db).SetTestFault(&Fault::Hook, &state);
    (void)InRelaFrame();
    Observe observe(state);
    auto held = Peer::HoldActive(*db); Peer::SealActive(*db);
    WriteBatch batch; Ok(batch.Put("rejected", "never"));
    auto writer = std::async(std::launch::async, [&] { return db->Write({}, batch); });
    struct Drain {
        DB& db; decltype(held)& active_lock; Fault& state; std::future<Status>& writer;
        ~Drain() {
            if (active_lock.owns_lock()) active_lock.unlock();
            state.Release();
            db.BeginShutdown();
            if (writer.valid()) writer.wait();
            // The allocator observer and callback state must survive every
            // borrower, including an assertion failure during setup. Clearing
            // the test callback before joined Close would race its argument.
            (void)db.Close();
            Peer::Context(db).SetTestFault(nullptr, nullptr);
        }
    } drain{*db, held, state, writer};
    background_fixture::Wait([&] { return state.waits > 0; }, "native writer never reached preadmission wait");
    Peer::RestartGovernor(*db);
    background_fixture::Wait([&] { return Peer::Notified(*db); }, "real governor width failure did not notify native owner");
    Require(writer.wait_for(5s) == std::future_status::ready, "governor failure did not cancel foreground admission");
    NoMemory(writer.get()); held.unlock();
    Peer::Routes(*db).StopLevelLoadWorkers();
    Require(state.refusals == 1 && state.pins == 0 && Peer::Inspect(Peer::Routes(*db)).unlocked,
            "native governor did not release width worker pins/locks");
    NoMemory(db->Resume()); Ok(independent->Put({}, "healthy", "independent"));
    NoMemory(db->Close()); Require(Peer::Joined(*db), "terminal governor Close left native borrowers alive");
    for (const auto& [file, bytes] : sources)
        Require(Bytes(file) == bytes, "terminal governor changed durable source authority");
    const auto wal_after = Bytes(wal);
    Require(wal_after.size() >= wal_before.size() && std::equal(wal_before.begin(), wal_before.end(), wal_after.begin()),
            "terminal governor changed acknowledged WAL authority");
    } // Drain and callback storage precede destruction of the closed owner.
    db.reset();
    Ok(DB::Open(background_fixture::Options(), path.string(), &db)); Check(*db, model);
    std::vector<uint8_t> value; Require(db->Get({}, "rejected", &value).IsNotFound(), "rejected writer replayed");
    Ok(db->Close()); Peer::Pause(*independent, false); Ok(independent->Close());
}
}
int main(int argc, char** argv) {
    char pattern[] = "/tmp/axiom-rela-failure-XXXXXX";
    const char* directory = ::mkdtemp(pattern); if (!directory) return 2;
    try {
        const std::string mode = argc == 2 ? argv[1] : "--all";
        Require(mode == "--all" || mode == "--serial" || mode == "--split" || mode == "--native" || mode == "--collector", "unknown width fixture mode");
        if (mode == "--all" || mode == "--collector") Collector();
        if (mode == "--all" || mode == "--serial") Direct(false);
        if (mode == "--all" || mode == "--split") Direct(true);
        if (mode == "--all" || mode == "--native") Native(fs::path(directory) / "db");
        fs::remove_all(directory);
        std::cout << "PASS width allocation refusal, mixed authority, joined lanes and native recovery " << mode << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " fixture=" << directory << '\n'; return 1;
    }
}
