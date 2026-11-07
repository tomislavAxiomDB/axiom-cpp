#include "axiom/db.h"
#include "database.h"
#include "db_options.h"
#include "trl_map.h"
#include "background_error_fixture.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>

namespace {
enum class Fault { None, Initial, Growth, Dense, Split, ThreadStart, Native };
std::atomic<Fault> fault{Fault::None};
std::atomic<unsigned> refusals{0}, allocations{0}, worker_arrivals{0};
std::atomic<int> active_pins{0};
std::atomic<bool> observe_pins{false}, realloc_was_pinned{false};
std::atomic<unsigned> thread_starts{0};
std::atomic<bool> thread_start_refused{false}, thread_start_wait_expired{false};
std::atomic<axiom::IoRetryContext*> native_owner{nullptr};
thread_local bool caller_lane = false;
thread_local bool failing_lane = false;
std::mutex held_mutex;
std::condition_variable held_changed;
bool held = false, release_held = false;

void Require(bool okay, const char* why) { if (!okay) throw std::runtime_error(why); }
void Reset(Fault mode) {
    refusals = 0; allocations = 0; worker_arrivals = 0;
    active_pins = 0; realloc_was_pinned = false;
    thread_starts = 0; thread_start_refused = false; thread_start_wait_expired = false;
    held = release_held = false;
    fault.store(mode, std::memory_order_release);
    observe_pins.store(true, std::memory_order_release);
}
void Disarm() {
    fault.store(Fault::None, std::memory_order_release);
    observe_pins.store(false, std::memory_order_release);
}
}
// std::thread calls pthread_create from libstdc++; executable interposition
// reaches that real launch boundary. Only the explicitly armed caller is used.
extern "C" int pthread_create(pthread_t* thread, const pthread_attr_t* attributes,
                                void* (*entry)(void*), void* argument) noexcept {
    using Create = int (*)(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
    static const auto real = reinterpret_cast<Create>(::dlsym(RTLD_NEXT, "pthread_create"));
    if (!real) return EAGAIN;
    const bool armed = fault.load(std::memory_order_acquire) == Fault::ThreadStart && caller_lane;
    if (armed && thread_starts.fetch_add(1) == 1) {
        thread_start_refused.store(true, std::memory_order_release); return EAGAIN;
    }
    const int result = real(thread, attributes, entry, argument);
    if (armed && result == 0) {
        std::unique_lock<std::mutex> lock(held_mutex);
        if (!held_changed.wait_for(lock, std::chrono::seconds(10), [] { return held; }))
            thread_start_wait_expired = true;
    }
    return result;
}
extern "C" uint64_t __real_rinne_halloc(size_t);
extern "C" uint64_t __real_rinne_hrealloc(uint64_t, size_t);
extern "C" void* __real_rinne_pin_and_translate_v14(uint64_t);
extern "C" void __real_rinne_release_v14(uint64_t);
extern "C" uint64_t __wrap_rinne_halloc(size_t size) {
    const auto mode = fault.load(std::memory_order_acquire);
    bool refuse = mode == Fault::Initial;
    if (mode == Fault::Dense) refuse = allocations.fetch_add(1) >= 1;
    if (mode == Fault::Native)
        refuse = axiom::current_io_retry_context == native_owner.load(std::memory_order_acquire);
    if ((mode == Fault::Split || mode == Fault::ThreadStart) && !caller_lane) {
        // Each split child sees one first dense allocation. The first accepted
        // child holds its real call; the second refuses dense then scalar alloc.
        if (!failing_lane) {
            const unsigned ordinal = worker_arrivals.fetch_add(1);
            if (ordinal == 0) {
                std::unique_lock<std::mutex> lock(held_mutex);
                held = true; held_changed.notify_all();
                held_changed.wait(lock, [] { return release_held; });
            } else if (ordinal == 1 && mode == Fault::Split) failing_lane = true;
        }
        refuse = failing_lane;
    }
    if (refuse) { refusals.fetch_add(1, std::memory_order_release); return 0; }
    return __real_rinne_halloc(size);
}
extern "C" uint64_t __wrap_rinne_hrealloc(uint64_t handle, size_t size) {
    if (fault.load(std::memory_order_acquire) == Fault::Growth) {
        if (active_pins.load() != 0) realloc_was_pinned = true;
        refusals.fetch_add(1, std::memory_order_release); return 0;
    }
    return __real_rinne_hrealloc(handle, size);
}
extern "C" void* __wrap_rinne_pin_and_translate_v14(uint64_t handle) {
    void* result = __real_rinne_pin_and_translate_v14(handle);
    if (observe_pins.load(std::memory_order_acquire)) active_pins.fetch_add(1);
    return result;
}
extern "C" void __wrap_rinne_release_v14(uint64_t handle) {
    if (observe_pins.load(std::memory_order_acquire)) active_pins.fetch_sub(1);
    __real_rinne_release_v14(handle);
}

namespace axiom {
struct ShutdownTestPeer {
    struct Image {
        std::array<uint8_t, kTrlChunkBitmapBytes> bitmap;
        TrlEntriesHandle handle;
        uint32_t count;
        size_t capacity;
        std::vector<uint8_t> bytes;
        bool unlocked;
        bool Same(const Image& other) const {
            return bitmap == other.bitmap && handle == other.handle && count == other.count &&
                capacity == other.capacity && bytes == other.bytes;
        }
    };
    static Chunk& At(TRLMap& map, size_t index) {
        auto& layout = *map.layout_;
        if (!TRLMap::LoadLevelChunk(layout.levels[0], layout.levels[0].baseChunk + index))
            map.EnsureSegment(layout, layout.levels[0].baseChunk + index);
        return *TRLMap::LoadLevelChunk(layout.levels[0], layout.levels[0].baseChunk + index);
    }
    static Image Save(TRLMap& map, size_t index = 0) {
        auto& chunk = At(map, index);
        Image image{chunk.bitmap, chunk.entries_handle, chunk.elementCount,
                    TrlChunkEntriesCapacity(chunk), {},
                    map.layout_->levels[0].storage->lock_bitmap[index].load() == 0};
        if (image.handle) {
            auto* bytes = static_cast<uint8_t*>(__real_rinne_pin_and_translate_v14(
                TrlEntriesRuntimeHandle(image.handle)));
            image.bytes.assign(bytes, bytes + image.capacity);
            __real_rinne_release_v14(TrlEntriesRuntimeHandle(image.handle));
        }
        return image;
    }
    static void RepairBitmapForOldControl(TRLMap& map, const Image& before) {
        // The old implementation returns after a refused allocation with only
        // the bitmap changed. Restore fixture-owned metadata before reporting
        // its intended negative; do not query a known inconsistent old map.
        auto& chunk = At(map, 0);
        if (chunk.entries_handle == before.handle && chunk.elementCount == before.count)
            chunk.bitmap = before.bitmap;
    }
    static void Scalar(TRLMap& map, uint64_t hash, const std::string& witness = {}) {
        map.InsertFromHash(hash, 1, false, witness);
    }
    static IoRetryContext& Context(DB& db) { return db.NativeForTesting()->shutdown_io_; }
    static bool RoutingOwnerBound(DB& db) {
        auto& native = *db.NativeForTesting();
        return RoutingOwnerBound(native);
    }
    static bool RoutingOwnerBound(Database& native) {
        return native.trl_map_->IoRetryOwner() == &native.shutdown_io_;
    }
    static void Pause(DB& db, bool pause) {
        auto& native = *db.NativeForTesting();
        {
            std::lock_guard<std::mutex> lock(native.compacting_mutex_);
            native.manual_compaction_active_.store(pause);
        }
        native.compaction_cv_.notify_all();
        if (pause) {
            std::unique_lock<std::mutex> lock(native.compaction_cv_mutex_);
            native.compaction_cv_.wait(lock, [&] { return native.CompactionQuiescent(); });
            native.trl_map_->StopLevelLoadWorkers();
        }
    }
    static std::string CurrentWal(DB& db) {
        auto& native = *db.NativeForTesting();
        std::lock_guard<std::mutex> lock(native.wal_mutex_);
        return native.current_wal_file_path_;
    }
    static bool Joined(DB& db) {
        const auto& native = *db.NativeForTesting();
        if (!native.shutdown_complete_.load() || native.in_flight_compactions_.load() ||
            native.in_flight_flushes_.load() || native.active_compaction_work_.load() ||
            native.shutdown_io_.retrying_requests()) return false;
        for (const auto& thread : native.flush_threads_) if (thread.joinable()) return false;
        for (const auto& thread : native.compaction_threads_) if (thread.joinable()) return false;
        return !native.wal_drain_thread_.joinable() && !native.wal_sync_thread_.joinable() &&
            !native.wal_retire_thread_.joinable() && !native.memtable_prepare_thread_.joinable();
    }
};
}

namespace {
using namespace axiom;
using Peer = ShutdownTestPeer;
namespace fs = std::filesystem;
std::vector<TRLMap::LevelConfig> Layout(unsigned chunks = 1) {
    TRLMap::LevelConfig level;
    level.bitSpacePower = kTrlSlotsPerChunkLog2 + (chunks == 4 ? 2 : chunks == 2 ? 1 : 0);
    level.lookaheadBits = 8; level.valueBits = 2; level.valueMin = 0; level.valueMax = 3;
    return {level};
}
uint64_t Hash(size_t slot, unsigned chunks = 1) {
    const auto bits = Layout(chunks)[0].bitSpacePower;
    return static_cast<uint64_t>(slot) << (64 - bits);
}
bool NoMemory(const std::function<void()>& operation) {
    try { operation(); }
    catch (const IoShutdownError& error) { return error.code().value() == ENOMEM; }
    return false;
}
void CheckOwner(IoRetryContext& owner, IoRetryContext& other) {
    Require(owner.error() == ENOMEM && owner.closing() &&
            owner.Resume() == IoRetryContext::ResumeResult::kTerminal,
            "allocation refusal was not terminal for its owner");
    Require(!other.error() && !other.closing(), "allocation refusal escaped its owner");
}
void Initial(bool standalone) {
    IoRetryContext owner, other;
    owner.SetAbortOnInvariantViolation(true); // ENOMEM is never an invariant abort.
    other.SetAbortOnInvariantViolation(true);
    TRLMap map(Layout(), 1, "", false, 0, 0, 0, {}, standalone ? nullptr : &owner);
    IoRetryScope unrelated(&other);
    const auto before = Peer::Save(map);
    Reset(Fault::Initial);
    const bool rejected = NoMemory([&] { Peer::Scalar(map, Hash(1), "attempted-witness"); });
    const int pins = active_pins.load(); Disarm();
    const auto after = Peer::Save(map);
    Peer::RepairBitmapForOldControl(map, before);
    Require(refusals == 1, "initial allocator refusal did not fire exactly once");
    Require(rejected, "allocation refusal was silently accepted: initial");
    Require(before.Same(after) && after.unlocked && pins == 0 && map.GetLevelPackedEntryCount(0) == 0,
            "initial allocation refusal changed route authority or retained owners");
    Require(!map.TakeSstableSegment("attempted-witness").empty(),
            "failure test lost the already appended witness rather than recording partial work");
    if (!standalone) CheckOwner(owner, other);
    else Require(!owner.error() && !other.error(), "standalone refusal latched ambient owner");
    std::cout << "initial allocation refusal preserved empty route authority\n";
}
void Growth() {
    IoRetryContext owner, other;
    TRLMap map(Layout(), 1, "", false, 0, 0, 0, {}, &owner);
    Peer::Scalar(map, Hash(0));
    bool reached = false;
    for (size_t slot = 1; slot < 128; ++slot) {
        const auto before = Peer::Save(map);
        const auto count = map.GetLevelPackedEntryCount(0);
        Reset(Fault::Growth);
        const bool rejected = NoMemory([&] { Peer::Scalar(map, Hash(slot)); });
        const int pins = active_pins.load(); Disarm();
        if (!refusals.load()) { Require(!rejected && pins == 0, "non-growing insert failed"); continue; }
        reached = true;
        const auto after = Peer::Save(map);
        Peer::RepairBitmapForOldControl(map, before);
        Require(rejected, "allocation refusal was silently accepted: growth");
        Require(refusals == 1 && before.Same(after) && after.unlocked && pins == 0 &&
                !realloc_was_pinned && map.GetLevelPackedEntryCount(0) == count,
                "growth refusal changed the old handle, bytes, bitmap, count or pin ownership");
        for (size_t prior = 0; prior < slot; ++prior)
            Require(map.GetByHash(Hash(prior)) == std::vector<uint16_t>{1}, "growth refusal lost an existing route");
        Require(map.GetByHash(Hash(slot)).empty(), "failed growth published its route");
        CheckOwner(owner, other);
        // Standalone map inspection after a terminal refusal does not clear
        // its owner; exercise the real successful handle replacement as well.
        Peer::Scalar(map, Hash(slot));
        Require(map.GetByHash(Hash(slot)) == std::vector<uint16_t>{1}, "real grow after repair differs");
        break;
    }
    Require(reached, "fixture never reached a real scalar realloc request");
    std::cout << "growth allocation refusal preserved the original handle and bytes\n";
}
void DenseCount() {
    IoRetryContext owner;
    TRLMap map(Layout(2), 1, "", false, 0, 0, 0, {}, &owner);
    std::vector<uint64_t> hashes{Hash(0, 2), Hash(kTrlSlotsPerChunk, 2)};
    Reset(Fault::Dense);
    const bool rejected = NoMemory([&] { map.PutHashBatch(hashes.data(), hashes.size(), 1); });
    const int pins = active_pins.load(); Disarm();
    Require(rejected && allocations == 3 && refusals == 2, "dense-to-scalar refusal did not reach intended path");
    const auto first = Peer::Save(map, 0), second = Peer::Save(map, 1);
    Require(first.count == 1 && second.count == 0 && first.unlocked && second.unlocked && pins == 0 &&
            map.GetLevelPackedEntryCount(0) == 1, "partial dense publication lost its committed count");
    Require(map.GetByHash(hashes[0]) == std::vector<uint16_t>{1} && map.GetByHash(hashes[1]).empty(),
            "dense failure did not preserve exactly its successful prefix");
}
void ReplaceFailure() {
    IoRetryContext owner;
    TRLMap map(Layout(), 1, "", false, 0, 0, 0, {}, &owner);
    Peer::Scalar(map, Hash(0)); map.BeginReplaceEpoch();
    const auto before = Peer::Save(map);
    uint64_t hash = Hash(1);
    Reset(Fault::Initial);
    const bool rejected = NoMemory([&] { map.PutHashBatch(&hash, 1, 1, {}, true); });
    const int pins = active_pins.load(); Disarm();
    const auto after = Peer::Save(map);
    Peer::RepairBitmapForOldControl(map, before);
    Require(rejected && refusals == 1 && before.Same(after) && after.unlocked && pins == 0 &&
            map.GetLevelPackedEntryCount(0) == 1,
            "claimed replacement refusal changed its source or retried scalar mutation");
    Require(map.GetByHash(Hash(0)) == std::vector<uint16_t>{1} && map.GetByHash(Hash(1)).empty(),
            "claimed replacement refusal lost its original route");
}
void Split(bool fail_start) {
    IoRetryContext owner, unrelated;
    unrelated.SetAbortOnInvariantViolation(true);
    TRLMap map(Layout(4), 1, "", false, 0, 0, 0, {}, &owner);
    // The production split threshold and geometry are unchanged. Four actual
    // chunk-aligned spans use the existing 4*65536-key threshold.
    constexpr size_t per_lane = 65536;
    std::vector<uint64_t> hashes(4 * per_lane);
    for (size_t lane = 0; lane < 4; ++lane)
        std::fill_n(hashes.begin() + lane * per_lane, per_lane, Hash(lane * kTrlSlotsPerChunk, 4));
    Reset(fail_start ? Fault::ThreadStart : Fault::Split);
    auto action = std::async(std::launch::async, [&] {
        caller_lane = true;
        IoRetryScope unrelated_scope(&unrelated);
        try { map.PutHashBatch(hashes.data(), hashes.size(), 1); }
        catch (const IoShutdownError& error) { return error.code().value(); }
        return 0;
    });
    struct Release {
        std::future<int>& action;
        ~Release() {
            { std::lock_guard<std::mutex> lock(held_mutex); release_held = true; }
            held_changed.notify_all();
            if (action.valid()) action.wait();
            Disarm();
        }
    } release{action};
    background_fixture::Wait([&] {
        return fail_start ? thread_start_refused.load() : refusals.load() >= 2;
    }, "split refusal did not reach its intended allocator/launch boundary");
    {
        std::lock_guard<std::mutex> lock(held_mutex);
        Require(held && !release_held, "split fixture did not retain an accepted sibling");
    }
    Require(action.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready,
            "split returned before its accepted sibling completed");
    { std::lock_guard<std::mutex> lock(held_mutex); release_held = true; }
    held_changed.notify_all();
    Require(action.wait_for(std::chrono::seconds(10)) == std::future_status::ready,
            "split failed to join after the accepted sibling was released");
    const int expected = fail_start ? EAGAIN : ENOMEM;
    Require(action.get() == expected, "split swallowed or changed its allocation/launch failure");
    Require(owner.error() == expected && !unrelated.error() && !unrelated.closing(),
            "split failure escaped its explicit map owner into unrelated caller context");
    Require(!thread_start_wait_expired && (!fail_start || thread_starts == 2),
            "thread-start refusal was not after exactly one accepted held child");
    const int pins = active_pins.load(); Disarm();
    uint64_t packed = 0;
    for (size_t lane = 0; lane < 4; ++lane) {
        const auto image = Peer::Save(map, lane);
        Require(image.unlocked && (image.count == 0 || image.count == per_lane), "split left partial chunk ownership");
        packed += image.count;
    }
    Require(pins == 0 && packed == (fail_start ? 1 : 3) * per_lane && map.GetLevelPackedEntryCount(0) == packed,
            "split failed to retain exactly the completed sibling routes");
}
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
void ExactNoMemory(const Status& status) {
    Require(status.IsIOError() && status.message() == std::error_code(ENOMEM, std::system_category()).message(),
            "native route allocation failure lost its exact errno");
}
std::vector<uint8_t> Read(const fs::path& file) {
    std::ifstream input(file, std::ios::binary);
    Require(bool(input), "cannot read retained WAL evidence");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
void NativeLayoutOwners(const fs::path& root) {
    // Exercise each native construction branch with the same small fixture
    // resource settings. Only the layout selector differs; no workload runs.
    for (unsigned layout = 0; layout < 3; ++layout) {
        DatabaseConfig config;
        Ok(BuildPublicDatabaseConfig(background_fixture::Options(),
            (root / ("layout-owner-" + std::to_string(layout))).string(), &config));
        config.size_tiered = layout != 0;
        config.rolling_bottom = layout == 2;
        Database database(config);
        Require(Peer::RoutingOwnerBound(database), "native routing layout omitted its database error owner");
        database.Shutdown();
    }
}
void Native(const fs::path& root) {
    NativeLayoutOwners(root);
    std::unique_ptr<DB> db, other;
    Ok(DB::Open(background_fixture::Options(), (root / "db").string(), &db));
    Ok(DB::Open(background_fixture::Options(), (root / "other").string(), &other));
    Require(Peer::RoutingOwnerBound(*db) && Peer::RoutingOwnerBound(*other),
            "rolling routing map omitted its database error owner");
    Peer::Pause(*db, true);
    std::map<std::string, std::string> model;
    for (unsigned i = 0; i < 128; ++i) {
        auto key = "route-" + std::to_string(i), value = "value-" + std::to_string(i);
        Ok(db->Put({}, key, value)); model.emplace(key, value);
    }
    Ok(db->SyncWAL());
    const auto wal = Peer::CurrentWal(*db);
    const auto before = Read(wal);
    Require(!before.empty(), "acknowledged route fixture has no durable WAL");
    native_owner = &Peer::Context(*db);
    Reset(Fault::Native);
    struct ReleaseFault {
        ~ReleaseFault() { Disarm(); native_owner = nullptr; }
    } release_fault;
    const auto status = db->Flush();
    Disarm(); native_owner = nullptr;
    Require(refusals >= 2, "actual flush did not reach dense then scalar allocation refusal");
    ExactNoMemory(status); ExactNoMemory(db->Resume());
    Ok(other->Put({}, "independent", "healthy"));
    Peer::Pause(*db, false); ExactNoMemory(db->Close());
    Require(Peer::Joined(*db), "failed route publication left native workers live");
    const auto after = Read(wal);
    Require(after.size() >= before.size() && std::equal(before.begin(), before.end(), after.begin()),
            "failed route publication retired acknowledged WAL authority");
    db.reset();
    Ok(DB::Open(background_fixture::Options(), (root / "db").string(), &db));
    for (const auto& [key, value] : model) {
        std::vector<uint8_t> found; Ok(db->Get({}, key, &found));
        Require(std::string(found.begin(), found.end()) == value, "reopen lost an acknowledged route value");
    }
    Ok(db->Close()); Ok(other->Close());
}
}
int main(int argc, char** argv) {
    char pattern[] = "/tmp/axiom-trl-insert-failure-XXXXXX";
    const char* directory = ::mkdtemp(pattern);
    if (!directory) return 2;
    try {
        const std::string mode = argc == 2 ? argv[1] : "all";
        Require(argc <= 2, "unexpected fixture arguments");
        if (mode == "all" || mode == "--initial") { Initial(false); Initial(true); }
        if (mode == "all" || mode == "--growth") Growth();
        if (mode == "all" || mode == "--batch") { DenseCount(); ReplaceFailure(); Split(false); Split(true); }
        if (mode == "all" || mode == "--native") Native(directory);
        Require(mode == "all" || mode == "--initial" || mode == "--growth" ||
                mode == "--batch" || mode == "--native", "unknown fixture mode");
        fs::remove_all(directory);
        std::cout << "TRL allocation refusal ownership passed\n";
        return 0;
    } catch (const std::exception& error) {
        Disarm();
        std::cerr << "FAIL " << error.what() << "; retained fixture " << directory << '\n';
        return 1;
    }
}
