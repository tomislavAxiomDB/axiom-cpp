#include "axiom/db.h"
#include "background_error_fixture.h"
#include "database.h"
#include "trl_map.h"
#include "wal_frame.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <unwind.h>

extern "C" uint64_t __real_rinne_halloc(size_t);
extern "C" void __real_rinne_hfree(uint64_t);
extern "C" void* __real_rinne_pin_and_translate_v14(uint64_t);
extern "C" void __real_rinne_release_v14(uint64_t);
// Address-only ABI guard: fault the actual split allocator, never a setup
// allocation or a similar allocation made by a different routing operation.
extern "C" void split_frame() asm(
    "_ZN5axiom6TRLMap23SplitRepackWidenedChunkERNS0_6LayoutERNS0_14MigrationStateEmmPKNS0_23PublishedSplitInsertionE");

namespace axiom {
struct ShutdownTestPeer {
    struct Image {
        std::array<uint8_t, kTrlChunkBitmapBytes> bitmap{};
        TrlEntriesHandle handle = 0;
        uint32_t count = 0;
        size_t capacity = 0;
        std::vector<uint8_t> bytes;
        bool Same(const Image& other) const {
            return bitmap == other.bitmap && handle == other.handle && count == other.count &&
                capacity == other.capacity && bytes == other.bytes;
        }
    };
    struct State {
        bool migrating = false, unlocked = true;
        uint64_t flips = 0, packed = 0, credit = 0;
        int64_t frontier = -1;
        std::vector<uint8_t> authority;
    };
    static Image Save(const TRLMap::LevelState& level, uint64_t local) {
        Image image;
        const auto* chunk = TRLMap::LoadLevelChunk(level, level.baseChunk + local);
        if (!chunk) return image;
        image.bitmap = chunk->bitmap; image.handle = chunk->entries_handle;
        image.count = chunk->elementCount; image.capacity = TrlChunkEntriesCapacity(*chunk);
        if (image.handle) {
            const auto runtime_handle = TrlEntriesRuntimeHandle(image.handle);
            const auto* bytes = static_cast<const uint8_t*>(__real_rinne_pin_and_translate_v14(
                runtime_handle));
            struct ReleasePin {
                uint64_t handle;
                ~ReleasePin() { __real_rinne_release_v14(handle); }
            } pin{runtime_handle};
            image.bytes.assign(bytes, bytes + image.capacity);
        }
        return image;
    }
    static std::vector<Image> SaveParents(TRLMap& map, uint32_t li) {
        const auto& level = map.layout_->levels[li];
        std::vector<Image> result;
        for (uint64_t i = 0; i < level.chunkCount; ++i) result.push_back(Save(level, i));
        return result;
    }
    // Called only by the actual split invocation, which owns geometry and
    // the current source parent. No observer races layout publication.
    static bool Splitting(TRLMap& map, uint32_t li, bool lazy) {
        const auto* migration = map.layout_->levels[li].migration;
        return migration && migration->modified_level == li &&
            migration->lazy_regeneration_widen == lazy;
    }
    static uint64_t Flips(TRLMap& map, uint32_t li) {
        const auto* migration = map.layout_->levels[li].migration;
        return migration ? migration->flips.load(std::memory_order_acquire) : 0;
    }
    static State Inspect(TRLMap& map, uint32_t li) {
        State state;
        // No queued migration work exists in these serial invocations.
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
        const auto& level = map.layout_->levels[li];
        add(level);
        if (const auto* migration = level.migration) {
            state.migrating = true;
            state.flips = migration->flips.load();
            state.frontier = migration->widen_frontier.load();
            for (uint64_t i = 0; i < migration->old_num_chunks; ++i)
                state.authority.push_back(migration->old_chunk_valid[i].load());
            add(migration->staging_levels[li]);
        }
        state.credit = map.migration_credit_live_.load();
        return state;
    }
    static uint64_t Projected(TRLMap& map, uint32_t li) {
        const auto bits = map.layout_->levels[li].cfg.bitSpacePower;
        if (bits >= 60 || map.MinLiveKnownBits(li) <= bits)
            throw std::runtime_error("fixture has no witnessed quotient bit to promote");
        return static_cast<uint64_t>(static_cast<double>(uint64_t{1} << bits) *
            TRLMap::kMemoryOptimalMaxFill) + 1;
    }
    static void BeginLazy(TRLMap& map) {
        if (!map.WidenLevelBitspace(0, true, true))
            throw std::runtime_error("fixture could not publish ordinary lazy migration");
    }
    static void DrainLazy(TRLMap& map) { (void)map.DrainLazyWidenMigration(); }
    static Database& Native(DB& db) { return *db.NativeForTesting(); }
    static TRLMap& Routes(DB& db) { return *Native(db).trl_map_; }
    static IoRetryContext& Context(DB& db) { return Native(db).shutdown_io_; }
    static void Pause(DB& db) {
        auto& native = Native(db);
        { std::lock_guard<std::mutex> lock(native.compacting_mutex_); native.manual_compaction_active_.store(true); }
        native.compaction_cv_.notify_all();
        std::unique_lock<std::mutex> lock(native.compaction_cv_mutex_);
        native.compaction_cv_.wait(lock, [&] { return native.CompactionQuiescent(); });
        lock.unlock();
        native.trl_map_->StopLevelLoadWorkers();
    }
    static uint32_t NativeLevel(DB& db, uint64_t expected) {
        auto& native = Native(db); auto& map = Routes(db);
        if (!native.manual_compaction_active_.load() || native.in_flight_flushes_.load() ||
            native.in_flight_compactions_.load() || native.active_compaction_work_.load() ||
            map.level_load_thread_.joinable() || !native.L0GenerationReadyOnDisk())
            throw std::runtime_error("fixture source owners have not quiesced");
        uint32_t selected = UINT32_MAX;
        for (uint32_t li = 0; li < map.layout_->levels.size(); ++li) {
            if (!map.GetLevelPackedEntryCount(li)) continue;
            const auto& level = map.layout_->levels[li];
            if (selected != UINT32_MAX || level.migration || level.cfg.alt_width_active ||
                map.GetLevelPackedEntryCount(li) != expected)
                throw std::runtime_error("fixture has no single stationary native population");
            unsigned populated = 0;
            for (uint64_t i = 0; i < level.chunkCount; ++i)
                if (const auto* chunk = TRLMap::LoadLevelChunk(level, level.baseChunk + i);
                    chunk && chunk->elementCount) ++populated;
            if (populated < 2) throw std::runtime_error("fixture needs two actual native parents");
            selected = li;
        }
        if (selected == UINT32_MAX) throw std::runtime_error("fixture has no native routing source");
        (void)Projected(map, selected);
        return selected;
    }
    static void NativeWiden(DB& db, uint32_t li, uint64_t projected) {
        auto& native = Native(db);
        IoRetryScope scope(&native.shutdown_io_);
        try {
            if (!Routes(db).EnsureLevelCapacity(li, projected))
                throw std::runtime_error("direct native capacity call refused its witnessed transition");
        } catch (const IoShutdownError& failure) {
            if (native.shutdown_io_.error() != failure.code().value() || !native.shutdown_io_.closing())
                throw std::runtime_error("eager allocation did not latch its actual native owner");
            // The serial invocation and all geometry/parent owners have
            // unwound before this supported direct caller notifies shutdown.
            native.NotifyShutdownIoFailure();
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
namespace fs = std::filesystem;
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
void NoMemory(const Status& status) {
    Require(status.IsIOError() && status.message() == std::error_code(ENOMEM, std::system_category()).message(),
        "eager failure lost concrete ENOMEM");
}
struct Fault {
    TRLMap& map;
    uint32_t level;
    unsigned ordinal;
    bool lazy = false, after_flip = false, armed = true;
    unsigned allocations = 0, refusals = 0;
    uint64_t flips_at_failure = 0;
    uint64_t first_child_flips = UINT64_MAX;
    std::atomic<int> pins{0};
    std::array<std::atomic<uint64_t>, 32> children{};
    std::array<std::atomic<unsigned>, 32> frees{};
    std::atomic<unsigned> accepted{0};
    std::atomic<bool> overflow{false};
};
std::atomic<Fault*> observed{nullptr};
thread_local Fault* operation = nullptr;
thread_local unsigned local_pins = 0;
struct Observe {
    explicit Observe(Fault& state) { Require(!observed.exchange(&state), "overlapping eager fixture"); }
    ~Observe() { observed = nullptr; }
};
struct Operation {
    explicit Operation(Fault& state) { Require(!operation && !local_pins, "overlapping eager invocation"); operation = &state; }
    ~Operation() { operation = nullptr; }
};
bool InSplit() noexcept {
    bool found = false;
    _Unwind_Backtrace([](_Unwind_Context* context, void* opaque) {
        if (_Unwind_GetRegionStart(context) == reinterpret_cast<_Unwind_Ptr>(&split_frame)) {
            *static_cast<bool*>(opaque) = true; return _URC_END_OF_STACK;
        }
        return _URC_NO_REASON;
    }, &found);
    return found;
}
void Freed(const Fault& state) {
    Require(!state.overflow && state.accepted <= state.children.size(), "fixture child ownership tracking overflowed");
    for (unsigned i = 0; i < state.accepted; ++i)
        Require(state.frees[i] == 1, "split child allocation leaked or was freed more than once");
}
void Preserved(TRLMap& map, uint32_t li, const std::vector<Peer::Image>& before, const Fault& fault) {
    const auto after = Peer::Inspect(map, li);
    uint64_t entries = 0; for (const auto& image : before) entries += image.count;
    Require(after.migrating && after.unlocked && after.credit == 0 && after.packed == entries &&
        map.GetLevelPackedEntryCount(li) == entries && after.flips == fault.flips_at_failure &&
        after.authority.size() == before.size(), "failed split lost mixed authority, a lock, or exact population");
    Require(fault.pins == 0 && local_pins == 0, "failed split retained a packed entries pin");
    const auto parents = Peer::SaveParents(map, li);
    uint64_t retired = 0;
    for (size_t i = 0; i < before.size(); ++i) {
        if (after.authority[i]) Require(before[i].Same(parents[i]), "refused/unvisited parent bytes changed");
        else { ++retired; Require(parents[i].count == 0 && parents[i].handle == 0, "retired parent retained duplicate ownership"); }
    }
    Require(retired == after.flips, "authority bitmap differs from completed migration count");
    if (!fault.lazy) Require(after.frontier == static_cast<int64_t>(before.size() - retired) - 1,
        "eager frontier does not describe the retained old parents");
}
}

extern "C" uint64_t __wrap_rinne_halloc(size_t bytes) {
    auto* state = operation;
    if (!state || !state->armed || !InSplit() || !Peer::Splitting(state->map, state->level, state->lazy))
        return __real_rinne_halloc(bytes);
    const auto ordinal = state->allocations++;
    const auto flips = Peer::Flips(state->map, state->level);
    if (!state->refusals && (state->after_flip ? state->first_child_flips < flips : ordinal == state->ordinal)) {
        state->flips_at_failure = flips; ++state->refusals; return 0;
    }
    const auto handle = __real_rinne_halloc(bytes);
    if (handle) {
        if (state->first_child_flips == UINT64_MAX) state->first_child_flips = flips;
        const auto index = state->accepted.fetch_add(1);
        if (index < state->children.size()) state->children[index] = handle;
        else state->overflow = true;
    }
    return handle;
}
extern "C" void __wrap_rinne_hfree(uint64_t handle) {
    if (auto* state = observed.load())
        for (unsigned i = 0; i < std::min<unsigned>(state->accepted, state->children.size()); ++i)
            if (state->children[i] == handle) ++state->frees[i];
    __real_rinne_hfree(handle);
}
extern "C" void* __wrap_rinne_pin_and_translate_v14(uint64_t handle) {
    auto* result = __real_rinne_pin_and_translate_v14(handle);
    if (operation) { ++local_pins; ++operation->pins; }
    return result;
}
extern "C" void __wrap_rinne_release_v14(uint64_t handle) {
    if (operation && local_pins) { --local_pins; --operation->pins; }
    __real_rinne_release_v14(handle);
}

namespace {
std::vector<uint64_t> Populate(TRLMap& map) {
    constexpr unsigned bits = kTrlSlotsPerChunkLog2 + 2;
    std::vector<uint64_t> hashes;
    for (uint64_t chunk = 0; chunk < 4; ++chunk)
        for (unsigned half = 0; half < 2; ++half)
            for (unsigned duplicate = 0; duplicate < 2; ++duplicate)
                hashes.push_back((chunk * kTrlSlotsPerChunk + half * (kTrlSlotsPerChunk / 2) + 3) << (64 - bits));
    map.NotifyBucketCreated(1); map.PutHashBatch(hashes.data(), hashes.size(), 1);
    return hashes;
}
using Routes = std::map<uint64_t, std::vector<uint16_t>>;
Routes ReadRoutes(TRLMap& map, const std::vector<uint64_t>& hashes) {
    Routes routes;
    for (auto hash : hashes) {
        auto values = map.GetByHash(hash); std::sort(values.begin(), values.end());
        Require(!values.empty(), "fixture has a missing seed route"); routes.emplace(hash, std::move(values));
    }
    return routes;
}
void Direct(unsigned refuse, bool ownerless) {
    IoRetryContext owner, unrelated;
    owner.SetAbortOnInvariantViolation(true); unrelated.SetAbortOnInvariantViolation(true);
    auto map = std::make_unique<TRLMap>(uint64_t{1} << (kTrlSlotsPerChunkLog2 + 2),
        8, 2, 1, "", false, 0, 0, 0, DiagnosticContext{}, ownerless ? nullptr : &owner);
    const auto hashes = Populate(*map);
    const auto routes = ReadRoutes(*map, hashes);
    const auto before = Peer::SaveParents(*map, 0);
    const auto projected = Peer::Projected(*map, 0);
    Fault state{*map, 0, refuse}; Observe observe(state);
    (void)InSplit();
    int error = 0;
    {
        IoRetryScope ambient(&unrelated); Operation invocation(state);
        try { Require(map->EnsureLevelCapacity(0, projected), "eager capacity transition was not attempted"); }
        catch (const IoShutdownError& failure) { error = failure.code().value(); }
    }
    state.armed = false;
    Require(error == ENOMEM && state.refusals == 1 && state.allocations == refuse + 1,
        "fixture did not refuse the selected actual split allocation");
    Require(state.flips_at_failure == refuse / 2, "fixture did not reach intended completed-parent prefix");
    Require(!unrelated.error() && !unrelated.closing(), "eager failure poisoned unrelated ambient owner");
    if (!ownerless) Require(owner.error() == ENOMEM && owner.Resume() == IoRetryContext::ResumeResult::kTerminal,
        "eager refusal did not permanently latch its map owner");
    else Require(!owner.error(), "ownerless eager refusal changed an unbound owner");
    Preserved(*map, 0, before, state);
    Require(ReadRoutes(*map, hashes) == routes, "mixed eager authority lost route multiplicity");
    map.reset(); Freed(state);
}
void LazyRetry() {
    IoRetryContext owner;
    auto map = std::make_unique<TRLMap>(uint64_t{1} << (kTrlSlotsPerChunkLog2 + 2),
        8, 2, 1, "", false, 0, 0, 0, DiagnosticContext{}, &owner);
    const auto hashes = Populate(*map); const auto routes = ReadRoutes(*map, hashes);
    const auto before = Peer::SaveParents(*map, 0);
    Peer::BeginLazy(*map);
    {
        Fault state{*map, 0, 3, true}; Observe observe(state);
        bool refused = false;
        { Operation invocation(state); try { Peer::DrainLazy(*map); } catch (const std::bad_alloc&) { refused = true; } }
        state.armed = false;
        Require(refused && state.refusals == 1 && state.flips_at_failure == 1 && !owner.error() && !owner.closing(),
            "shared lazy split lost its existing recoverable allocation contract");
        Preserved(*map, 0, before, state);
        Require(ReadRoutes(*map, hashes) == routes, "lazy refusal changed readable authority");
        Require(state.accepted == 3 && state.frees[0] == 0 && state.frees[1] == 0 && state.frees[2] == 1,
            "lazy refusal did not retain completed children and free only its incomplete child");
    } // Successful retry may legitimately reuse the refused parent's freed handle ID.
    Peer::DrainLazy(*map);
    const auto after = Peer::Inspect(*map, 0);
    Require(!after.migrating && after.unlocked && after.credit == 0 && after.packed == hashes.size() &&
        ReadRoutes(*map, hashes) == routes && !owner.error(), "lazy allocation retry failed to complete exact routing");
    map.reset();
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
    Ok(DB::Open(options, path.string(), &db)); NativeDrain outer_drain{db};
    Ok(DB::Open(options, path.string() + "-independent", &independent));
    Peer::Pause(*db);
    std::map<std::string, std::string> model;
    // Existing small correctness workload: the first cohort crosses the
    // ordinary two-chunk birth threshold; all geometry comes from the native
    // unchanged cost/FPR policy. Assert actual parents before faulting.
    unsigned index = 0;
    for (unsigned count : {208u, 48u}) {
        for (unsigned item = 0; item < count; ++item, ++index) {
            const auto key = "key-" + std::to_string(index), value = "value-" + std::to_string(index);
            Ok(db->Put({}, key, value)); model[key] = value;
        }
        Ok(db->Flush());
    }
    const auto li = Peer::NativeLevel(*db, model.size());
    auto& map = Peer::Routes(*db);
    const auto before = Peer::SaveParents(map, li);
    const auto projected = Peer::Projected(map, li);
    Ok(db->Put({}, "wal-retained", "acknowledged")); model["wal-retained"] = "acknowledged";
    Ok(db->SyncWAL());
    std::map<fs::path, std::vector<uint8_t>> sources;
    for (const auto& file : fs::directory_iterator(path))
        if (file.path().extension() == ".sst" || file.path().extension() == ".trl") sources.emplace(file.path(), Bytes(file.path()));
    Require(!sources.empty(), "native eager fixture has no durable routing source");
    const auto wal = Peer::Wal(*db);
    const auto wal_before = Bytes(wal);
    Require(wal_before.size() > wal_frame::kPage, "native eager fixture has no acknowledged WAL frame");
    {
        Fault state{map, li, 0, false, true}; Observe observe(state); NativeDrain callback_drain{db};
        (void)InSplit();
        int error = 0;
        { Operation invocation(state); try { Peer::NativeWiden(*db, li, projected); }
          catch (const IoShutdownError& failure) { error = failure.code().value(); } }
        state.armed = false;
        Require(error == ENOMEM && state.refusals == 1 && state.flips_at_failure > state.first_child_flips,
            "direct native capacity call did not reach a real allocation after a completed split");
        Preserved(map, li, before, state);
        NoMemory(db->Resume()); NoMemory(db->Put({}, "refused", "never"));
        Ok(independent->Put({}, "healthy", "independent")); Ok(independent->SyncWAL());
        NoMemory(db->Close()); Require(Peer::Joined(*db), "native eager Close left borrowers alive");
        for (const auto& [file, bytes] : sources) Require(Bytes(file) == bytes, "native eager Close changed source bytes");
        const auto wal_after = Bytes(wal);
        Require(wal_after.size() >= wal_before.size() && std::equal(wal_before.begin(), wal_before.end(), wal_after.begin()),
            "native eager Close changed acknowledged WAL authority");
        db.reset(); Freed(state);
        for (const auto& [file, bytes] : sources) Require(Bytes(file) == bytes, "terminal routing destruction changed source bytes");
    }
    Ok(DB::Open(options, path.string(), &db));
    for (const auto& [key, expected] : model) {
        std::vector<uint8_t> value; Ok(db->Get({}, key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "native eager recovery lost acknowledged value");
    }
    std::map<std::string, std::string> actual;
    auto iterator = db->NewIterator();
    for (iterator->SeekToFirst(); iterator->Valid(); iterator->Next())
        actual.emplace(iterator->key().ToString(), iterator->value().ToString());
    Ok(iterator->status()); Require(actual == model, "native eager full recovery model differs");
    iterator.reset(); Ok(db->Close()); Ok(independent->Close());
    std::cout << "PASS direct native eager capacity allocation failure preserves source/WAL and complete model\n";
}
}

int main(int argc, char** argv) {
    char pattern[] = "/tmp/axiom-eager-widen-failure-XXXXXX";
    const char* directory = ::mkdtemp(pattern); if (!directory) return 2;
    try {
        Require(argc <= 2, "unexpected fixture arguments");
        const std::string mode = argc == 2 ? argv[1] : "--all";
        Require(mode == "--all" || mode == "--direct" || mode == "--lazy" || mode == "--native", "unknown eager fixture mode");
        if (mode == "--all" || mode == "--direct") { Direct(0, false); Direct(1, false); Direct(3, false); Direct(3, true); }
        if (mode == "--all" || mode == "--lazy") LazyRetry();
        if (mode == "--all" || mode == "--native") Native(fs::path(directory) / "db");
        fs::remove_all(directory);
        std::cout << "PASS eager split ENOMEM preserves mixed authority, lazy retries and joined recovery " << mode << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << directory << '\n'; return 1;
    }
}
