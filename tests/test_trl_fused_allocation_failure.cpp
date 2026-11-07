#include "bucket_id_allocator.h"
#include "axiom/db.h"
#include "background_error_fixture.h"
#include "bucket_metadata.h"
#include "column_family_registry.h"
#include "compaction_executor.h"
#include "compaction_route_pipeline.h"
#include "database.h"
#include "flush.h"
#include "trl_map.h"
#include "wal_frame.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unwind.h>
#include <unistd.h>

namespace axiom {
struct ShutdownTestPeer {
    struct Image {
        std::array<uint8_t, kTrlSlotsPerChunk / 8> bitmap{};
        uint64_t handle = 0;
        uint32_t count = 0;
        size_t capacity = 0;
        std::vector<uint8_t> bytes;
        bool operator==(const Image& other) const {
            return bitmap == other.bitmap && handle == other.handle && count == other.count &&
                capacity == other.capacity && bytes == other.bytes;
        }
    };
    static std::vector<Image> Images(TRLMap& map, uint32_t level) {
        std::vector<Image> images;
        const auto& state = map.layout_->levels.at(level);
        for (uint64_t i = 0; i < state.chunkCount; ++i) {
            Image image;
            if (const auto* chunk = TRLMap::LoadLevelChunk(state, state.baseChunk + i)) {
                image.bitmap = chunk->bitmap; image.handle = chunk->entries_handle;
                image.count = chunk->elementCount; image.capacity = TrlChunkEntriesCapacity(*chunk);
                if (image.handle) {
                    const auto handle = TrlEntriesRuntimeHandle(image.handle);
                    auto* bytes = static_cast<const uint8_t*>(rinne_pin_and_translate_v14(handle));
                    try { image.bytes.assign(bytes, bytes + image.capacity); }
                    catch (...) { rinne_release_v14(handle); throw; }
                    rinne_release_v14(handle);
                }
            }
            images.push_back(std::move(image));
        }
        return images;
    }
    static pthread_rwlock_t* WidthMutex(TRLMap& map) {
        return static_cast<pthread_rwlock_t*>(map.width_freeze_.native_handle());
    }
    static bool Unlocked(TRLMap& map) {
        for (const auto& level : map.layout_->levels)
            for (uint64_t i = 0; i < level.chunkCount; ++i)
                if (level.storage->lock_bitmap[i].load()) return false;
        for (const auto& writers : map.level_writers_) if (writers.load()) return false;
        return true;
    }
    static uint64_t ValueEntries(TRLMap& map, uint16_t value) { return map.value_entries_[value].load(); }
    static IoRetryContext& Context(Database& db) { return db.shutdown_io_; }
    static Database& Native(DB& db) { return *db.NativeForTesting(); }
    static bool Sources(Database& db) { return db.L0GenerationReadyOnDisk(); }
    static std::string Wal(Database& db) {
        std::lock_guard<std::mutex> lock(db.wal_mutex_); return db.current_wal_file_path_;
    }
    static void Pause(Database& db, bool value) {
        { std::lock_guard<std::mutex> lock(db.compacting_mutex_); db.manual_compaction_active_.store(value); }
        db.compaction_cv_.notify_all();
        if (value) {
            std::unique_lock<std::mutex> lock(db.compaction_cv_mutex_);
            if (!db.compaction_cv_.wait_for(lock, std::chrono::seconds(10), [&] {
                return db.in_flight_compactions_.load() == 0 && db.active_compaction_work_.load() == 0;
            })) throw std::runtime_error("fixture compaction owners did not drain");
        }
    }
    // Run the real manual, non-rewrite coordinator while automatic claims
    // remain paused. Match CompactionWorkerThread's typed failure boundary:
    // TryCompactOneTier has drained accepted route borrowers before notification.
    static bool CompactEpoch(Database& db) {
        try {
            const bool worked = db.TryCompactOneTier(2, false);
            db.shutdown_io_.ThrowIfFailed();
            return worked;
        } catch (const IoShutdownError&) {
            db.NotifyShutdownIoFailure();
            throw;
        }
    }
    static bool EpochReady(Database& db) {
        const auto incoming = db.bucket_id_allocator_->GetCompleteRunsInTier(2);
        const auto bottom = db.bucket_id_allocator_->GetCompleteRunsInTier(3);
        return !db.config_.rolling_bottom && !db.config_.disable_wal &&
            db.config_.fold_idle_ms == 0 && !db.IdleFoldEligible() &&
            db.bucket_id_allocator_->NumTiers() == 4 &&
            db.bucket_id_allocator_->GetPhysicalRunCountInTier(0) == 0 &&
            db.bucket_id_allocator_->GetPhysicalRunCountInTier(1) == 0 &&
            db.bucket_id_allocator_->GetPhysicalRunCountInTier(2) == 1 &&
            incoming.size() == 1 && incoming.front().id == 9 &&
            db.bucket_id_allocator_->GetPhysicalRunCountInTier(3) == 1 &&
            bottom.size() == 1 && bottom.front().id == 12 &&
            db.RunsPerMergeForTier(2) == 2 &&
            !db.geometric_deepening_pending_.load() &&
            db.manual_compaction_active_.load() &&
            db.in_flight_compactions_.load() == 0 && db.active_compaction_work_.load() == 0;
    }
    static bool Notified(Database& db) { return db.shutdown_flag_.load() && db.RoutingStateRequiresReopen(); }
    static size_t Pending(Database& db) { return db.compaction_executor_->route_pipeline()->pending_tasks(); }
    static bool Joined(Database& db) {
        if (!db.shutdown_complete_.load() || db.in_flight_flushes_.load() || db.in_flight_compactions_.load() ||
            db.active_compaction_work_.load() || Pending(db) || db.shutdown_io_.retrying_requests()) return false;
        for (auto& thread : db.flush_threads_) if (thread.joinable()) return false;
        for (auto& thread : db.compaction_threads_) if (thread.joinable()) return false;
        return !db.memtable_prepare_thread_.joinable() && !db.wal_drain_thread_.joinable() &&
            !db.wal_sync_thread_.joinable() && !db.wal_retire_thread_.joinable();
    }
    static bool Retire(Database& db) {
        if (!Joined(db)) return false;
        db.RetireTerminalRouting();
        const auto memory = db.GetRouteTransientMemoryStats();
        return !db.trl_map_ && db.terminal_compaction_memory_.empty() && memory.gate_reserved_live_bytes == 0;
    }
};
}
namespace {
using namespace axiom;
using Peer = ShutdownTestPeer;
namespace fs = std::filesystem;
struct Fault {
    TRLMap* map = nullptr;
    IoRetryContext* invocation = nullptr;
    unsigned fail_at = 1;
    bool native = false, single_refusal = false;
    std::atomic<bool> refusal_claimed{false};
    std::atomic<unsigned> refused{0}, fused_calls{0}, matched_frames{0}, pinned_refusals{0};
    std::atomic<unsigned> partial_chunks{0};
    pthread_rwlock_t* width_mutex = nullptr;
    std::atomic<unsigned> width_freezes{0}, failure_publications{0};
    std::atomic<unsigned> frozen_publications{0}, wrong_publication_cause{0};
    std::atomic<bool> timed_out{false};
    std::mutex mutex;
    std::condition_variable changed;
    std::atomic<bool> held{false};
    bool released = false;
    void Release() { { std::lock_guard<std::mutex> lock(mutex); released = true; } changed.notify_all(); }
};
std::atomic<Fault*> fault{nullptr};
thread_local Fault* local_fault = nullptr;
thread_local unsigned local_allocations = 0, local_role = 0;
thread_local int local_pins = 0;
thread_local unsigned local_width_freezes = 0;
int ObserveFailurePublication(void* argument, const char* event) {
    auto& f = *static_cast<Fault*>(argument);
    if (std::strcmp(event, "compaction-inline-route-error-publication") == 0) {
        ++f.failure_publications;
        if (local_width_freezes != 0) ++f.frozen_publications;
        if (f.invocation->error() != ENOMEM) ++f.wrong_publication_cause;
    }
    return 0;
}
struct Observe {
    Fault& current;
    explicit Observe(Fault& value) : current(value) {
        current.width_mutex = Peer::WidthMutex(*current.map);
        if (fault.exchange(&value)) throw std::runtime_error("overlapping fused fault");
        if (current.native)
            current.invocation->SetTestFault(&ObserveFailurePublication, &current);
    }
    ~Observe() {
        current.Release();
        if (current.native) current.invocation->SetTestFault(nullptr, nullptr);
        fault = nullptr;
    }
};
}
// Name the real existing function only to discriminate the actual allocator
// origin. No production instrumentation/export or synthetic error is used.
extern "C" void fused_frame() asm(
    "_ZN5axiom6TRLMap41FusePublishedStableDestinationWidthFrozenEPKmPhmmRKSt6vectorItSaItEEtS3_mPNS0_23PublishedChunkLockStatsE");
namespace {
bool InFusedFrame() noexcept {
    bool found = false;
    _Unwind_Backtrace([](_Unwind_Context* frame, void* out) {
        if (_Unwind_GetRegionStart(frame) == reinterpret_cast<_Unwind_Ptr>(&fused_frame)) {
            *static_cast<bool*>(out) = true; return _URC_END_OF_STACK;
        }
        return _URC_NO_REASON;
    }, &found);
    return found;
}
}
// Observe the actual lock ownership of the executing thread. A different
// accepted route may still retain its own width freeze during this failure.
extern "C" int __real_pthread_rwlock_rdlock(pthread_rwlock_t*);
extern "C" int __real_pthread_rwlock_unlock(pthread_rwlock_t*);
extern "C" int __wrap_pthread_rwlock_rdlock(pthread_rwlock_t* mutex) {
    const int result = __real_pthread_rwlock_rdlock(mutex);
    auto* f = fault.load();
    if (result == 0 && f && mutex == f->width_mutex) {
        ++local_width_freezes;
        ++f->width_freezes;
    }
    return result;
}
extern "C" int __wrap_pthread_rwlock_unlock(pthread_rwlock_t* mutex) {
    auto* f = fault.load();
    const bool tracked = f && mutex == f->width_mutex && local_width_freezes != 0;
    const int result = __real_pthread_rwlock_unlock(mutex);
    if (result == 0 && tracked) --local_width_freezes;
    return result;
}
extern "C" uint64_t __real_rinne_halloc(size_t);
extern "C" void* __real_rinne_pin_and_translate_v14(uint64_t);
extern "C" void __real_rinne_release_v14(uint64_t);
extern "C" uint64_t __wrap_rinne_halloc(size_t bytes) {
    auto* f = local_fault;
    if (f && InFusedFrame()) {
        ++f->matched_frames;
        if (local_allocations++ == 0) local_role = f->fused_calls.fetch_add(1);
        if ((!f->native || local_role == 1) && local_allocations == f->fail_at &&
            (!f->single_refusal || !f->refusal_claimed.exchange(true))) {
            if (f->native) {
                std::unique_lock<std::mutex> lock(f->mutex);
                if (!f->changed.wait_for(lock, std::chrono::seconds(10), [&] { return f->held.load(); })) {
                    f->timed_out = true; throw std::runtime_error("accepted fused sibling did not finish mutation");
                }
            }
            if (local_pins) ++f->pinned_refusals;
            f->partial_chunks = local_allocations - 1;
            ++f->refused;
            return 0;
        }
    }
    return __real_rinne_halloc(bytes);
}
extern "C" void* __wrap_rinne_pin_and_translate_v14(uint64_t handle) {
    auto* value = __real_rinne_pin_and_translate_v14(handle); ++local_pins; return value;
}
extern "C" void __wrap_rinne_release_v14(uint64_t handle) {
    --local_pins; __real_rinne_release_v14(handle);
}
using Stats = axiom::TRLMap::PublishedRelocationStats;
extern "C" Stats RealRelocate(axiom::TRLMap*, uint64_t*, uint8_t*, size_t, size_t,
    uint16_t, const std::vector<uint16_t>&, int32_t, bool, unsigned, bool)
    asm("__real__ZN5axiom6TRLMap37RelocatePublishedHashBatchWidthFrozenEPmPhmmtRKSt6vectorItSaItEEibjb");
extern "C" Stats WrappedRelocate(axiom::TRLMap*, uint64_t*, uint8_t*, size_t, size_t,
    uint16_t, const std::vector<uint16_t>&, int32_t, bool, unsigned, bool)
    asm("__wrap__ZN5axiom6TRLMap37RelocatePublishedHashBatchWidthFrozenEPmPhmmtRKSt6vectorItSaItEEibjb");
extern "C" Stats WrappedRelocate(axiom::TRLMap* map, uint64_t* hashes, uint8_t* masks,
    size_t n, size_t bytes, uint16_t output, const std::vector<uint16_t>& values,
    int32_t deferred, bool packed, unsigned prefix, bool discard) {
    auto* f = fault.load();
    if (!f || map != f->map || axiom::current_io_retry_context != f->invocation)
        return RealRelocate(map, hashes, masks, n, bytes, output, values, deferred, packed, prefix, discard);
    struct Local {
        Fault* previous = local_fault;
        unsigned allocations = local_allocations, role = local_role;
        ~Local() { local_fault = previous; local_allocations = allocations; local_role = role; }
    } restore;
    local_fault = f; local_allocations = 0;
    const auto result = RealRelocate(map, hashes, masks, n, bytes, output, values, deferred, packed, prefix, discard);
    if (f->native && local_allocations && local_role == 0) {
        if (!result.fused_routes || !result.fused_locks.acquisitions)
            throw std::runtime_error("held callback did not complete actual fusion");
        std::unique_lock<std::mutex> lock(f->mutex);
        f->held = true; f->changed.notify_all();
        if (!f->changed.wait_for(lock, std::chrono::seconds(20), [&] { return f->released; })) {
            f->timed_out = true; throw std::runtime_error("fixture did not release accepted callback");
        }
    }
    return result;
}
namespace {
// Exact helper bodies/settings copied from test_young_run_fold.cpp. This is
// its established correctness topology, not a representative benchmark profile.
using namespace std::chrono_literals;
constexpr size_t kBottomKeys = 131072;
constexpr size_t kInitialResidentKeys = 1024;
constexpr size_t kGiantKeys = 32768;
constexpr size_t kFeederKeys = 512;
constexpr uint64_t kRouteLimit = 8ULL << 20;
using Model = std::map<size_t, uint8_t>;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::array<uint8_t, 8> Key(size_t index) {
    std::array<uint8_t, 8> key{};
    for (size_t i = 0; i < key.size(); ++i) {
        key[key.size() - i - 1] = static_cast<uint8_t>(index);
        index >>= 8;
    }
    return key;
}

std::vector<uint8_t> Value(size_t index, uint8_t generation) {
    // Include spanning records in both the large resident and hot overwrite
    // range, not just uniformly small keys whose cursors fit in one page.
    std::vector<uint8_t> value(index % 8192 == 0 ? 9000 : 72, generation);
    const auto key = Key(index);
    std::copy(key.begin(), key.end(), value.begin());
    return value;
}

axiom::DatabaseConfig Config(const std::filesystem::path& directory) {
    axiom::DatabaseConfig config;
    config.data_directory = directory.string();
    config.size_tiered = true;
    config.align_small_records = true;
    config.k_l0 = 2;
    config.k_general = 8;
    config.l0_max_generations = 2;
    config.num_memtables = 1;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 64u << 10;
    config.memtable_expected_entry_bytes = 96;
    config.memtable_pipeline_budget_bytes = 8u << 20;
    config.resident_pipeline_budget_bytes = 96u << 20;
    config.num_flush_threads = 1;
    config.num_flush_sort_threads = 1;
    config.num_compaction_threads = 1;
    config.merge_partitions = 4;
    config.disable_wal = true;
    config.trlmap_bit_space_power = 20;
    config.trlmap_lookahead_bits = 12;
    config.trlmap_widen_fill_ratio = 0.0;
    config.malloc_trim_interval_ms = 0;
    config.fold_idle_ms = 50;
    config.fold_min_runs = 2;
    config.fold_l0_min_runs = 0;
    return config;
}

std::vector<axiom::TRLMap::LevelConfig> Levels() {
    std::vector<axiom::TRLMap::LevelConfig> levels;
    auto add = [&](uint8_t value_bits, uint16_t lo, uint16_t hi) {
        axiom::TRLMap::LevelConfig level;
        level.bitSpacePower = 20;
        level.lookaheadBits = 12;
        level.valueBits = value_bits;
        level.valueMin = lo;
        level.valueMax = hi;
        levels.push_back(level);
    };
    add(1, 0, 1);     // L0 generation 0.
    add(1, 2, 3);     // L0 generation 1.
    add(2, 4, 7);     // Feeder: four routable IDs, eight physically reserved.
    add(1, 12, 13);   // Preterminal: exactly two routable IDs.
    add(0, 20, 20);   // Stable bottom: unchanged zero-bit route value.
    return levels;
}

std::vector<std::pair<uint32_t, uint32_t>> Ranges() {
    return {{0, 3}, {4, 11}, {12, 19}, {20, 22}};
}

uint32_t WriteRun(axiom::TRLMap& map, axiom::BucketIdAllocator& allocator,
                  const std::filesystem::path& directory, uint32_t tier,
                  uint32_t window, const std::vector<size_t>& keys,
                  uint8_t generation, uint64_t& sequence, Model& model) {
    std::error_code error;
    const std::string id = allocator.AllocateBucketInTier(tier, error, window);
    Require(!id.empty() && !error, "fixture run allocation failed");
    const uint32_t number = allocator.ParseBucketId(id);
    map.NotifyBucketCreated(static_cast<uint16_t>(number));
    axiom::Memtable memtable(64u << 20, 96);
    const uint64_t first_sequence = sequence;
    for (auto it = keys.rbegin(); it != keys.rend(); ++it) {
        const auto key = Key(*it);
        const auto value = Value(*it, generation);
        Require(memtable.Put(key.data(), key.size(), value.data(), value.size(),
                             sequence++) == axiom::Memtable::PutResult::kInserted,
                "fixture memtable rejected a key");
        model[*it] = generation;
    }
    const auto metadata = axiom::FlushMemtables(
        {&memtable}, id, directory.string(), 16, 16, 3, &map, error,
        nullptr, true);
    Require(metadata.has_value() && !error, "fixture run flush failed");
    Require(allocator.RegisterCompactedRun(number, first_sequence,
                sequence - 1, error) && !error, "fixture registration failed");
    return number;
}

std::vector<size_t> Consecutive(size_t start, size_t count) {
    std::vector<size_t> keys;
    keys.reserve(count);
    for (size_t i = 0; i < count; ++i) keys.push_back(start + i);
    return keys;
}

void Prepare(const std::filesystem::path& directory, Model& model,
             size_t young_keys = kInitialResidentKeys, size_t giant_keys = kGiantKeys) {
    Require(std::filesystem::create_directory(directory), "cannot create fixture");
    {
        axiom::Database empty(Config(directory));
        empty.Shutdown();
    }
    axiom::TRLMap map(Levels(), 1, directory.string(), false, 0.05);
    map.SetInsertDeltaCap(0);
    axiom::BucketIdAllocator allocator(directory.string(), 22, Ranges());
    std::error_code error;
    Require(allocator.Load(error) && !error, "cannot load empty allocator");
    uint64_t sequence = 1;
    Require(WriteRun(map, allocator, directory, 3, 1,
                Consecutive(0, kBottomKeys), 1, sequence, model) == 20,
            "bottom fixture did not use its canonical route value");
    Require(WriteRun(map, allocator, directory, 2, 2,
                Consecutive(0, giant_keys), 2, sequence, model) == 13,
            "giant fixture did not use its separate logical value");
    Require(WriteRun(map, allocator, directory, 2, 2,
                Consecutive(0, young_keys), 3, sequence, model) == 12,
            "young fixture did not use its logical value");
}

void AddFeeders(const std::filesystem::path& directory, size_t round, Model& model) {
    // The engine is closed while constructing the next durable input pair.
    // Their overlapping keys test cross-run recency; their disjoint new keys
    // force the resident's population to grow on every absorption.
    axiom::TRLMap map(Levels(), 1, directory.string(), false, 0.05);
    map.SetInsertDeltaCap(0);
    axiom::BucketIdAllocator allocator(directory.string(), 22, Ranges());
    std::error_code error;
    Require(allocator.Load(error) && !error, "cannot reopen fixture allocator");
    Require(allocator.GetCompleteRunsInTier(1).empty(), "old feeder survived");
    uint64_t sequence = 1000000 * (round + 1);
    for (size_t input = 0; input < 2; ++input) {
        auto keys = Consecutive(input * 128, kFeederKeys / 2);
        auto new_keys = Consecutive(kBottomKeys + round * kFeederKeys +
                                   input * (kFeederKeys / 2), kFeederKeys / 2);
        keys.insert(keys.end(), new_keys.begin(), new_keys.end());
        WriteRun(map, allocator, directory, 1, 4, keys,
                 static_cast<uint8_t>(3 + round * 2 + input), sequence, model);
    }
    Require(map.GetLevelPackedEntryCount(2) == 2 * kFeederKeys,
            "fixture lost duplicate source witnesses");
}


std::vector<TRLMap::LevelConfig> DirectLevels() {
    TRLMap::LevelConfig a;
    a.bitSpacePower = 14; a.lookaheadBits = 4; a.valueBits = 0;
    a.valueMin = a.valueMax = 0;
    auto b = a; b.valueMin = b.valueMax = 1;
    return {a, b}; // Existing frontier bitspace; physical chunks use the build's layout.
}
void Direct(unsigned fail_at, bool ownerless) {
    IoRetryContext owner, unrelated;
    owner.SetAbortOnInvariantViolation(true); unrelated.SetAbortOnInvariantViolation(true);
    TRLMap map(DirectLevels(), 1, "", false, 0, 0, 0, {}, ownerless ? nullptr : &owner);
    map.SetInsertDeltaCap(0);
    map.NotifyBucketCreatedCapped(1, 16, false);
    std::vector<uint64_t> resident{0x1000000000001234ULL, 0x5000000000001234ULL, 0x9000000000001234ULL};
    std::vector<uint64_t> incoming{0x1000800000005678ULL, 0x5000800000005678ULL, 0x9000800000005678ULL};
    map.PutHashBatch(resident.data(), resident.size(), 1);
    map.PutHashBatch(incoming.data(), incoming.size(), 0);
    Require(map.BeginValueWidthRefresh(1), "direct fixture has no stable refresh epoch");
    const auto before = Peer::Images(map, 1), source = Peer::Images(map, 0);
    std::vector<uint64_t> hashes;
    std::vector<uint8_t> masks;
    for (size_t i = 0; i < resident.size(); ++i) {
        hashes.push_back(resident[i]); masks.push_back(2);
        hashes.push_back(incoming[i]); masks.push_back(1);
    }
    Fault f; f.map = &map; f.invocation = &unrelated; f.fail_at = fail_at;
    int error = 0;
    {
        Observe observing(f);
        IoRetryScope scope(&unrelated);
        auto freeze = map.AcquireSweepWidthFreeze();
        try { (void)map.RelocatePublishedHashBatchWidthFrozen(hashes.data(), masks.data(), hashes.size(), 1, 1, {0, 1}, -1, true); }
        catch (const IoShutdownError& failure) { error = failure.code().value(); }
    }
    Require(error == ENOMEM && f.refused == 1 && f.partial_chunks == fail_at - 1 && !f.pinned_refusals && !local_pins,
            "direct fixture did not refuse the exact unpinned fused allocation");
    Require((ownerless ? owner.error() == 0 : owner.error() == ENOMEM) && !unrelated.error(),
            "fused allocation used unrelated ambient owner or invariant abort policy");
    const auto after = Peer::Images(map, 1);
    Require(source == Peer::Images(map, 0) && Peer::Unlocked(map), "failed fusion changed source authority or leaked a chunk/writer owner");
    for (size_t i = 0; i < before.size(); ++i) {
        bool completed = false;
        for (size_t group = 0; group < fail_at - 1; ++group)
            completed = completed || i == (resident[group] >> (64 - 14)) / kTrlSlotsPerChunk;
        if (completed) Require(after[i].count == before[i].count + 1 && after[i].handle != before[i].handle,
                               "completed fused chunk was rolled back or not published");
        else Require(after[i] == before[i], "refused/later fused chunk changed before allocation");
    }
    Require(map.GetLevelPackedEntryCount(0) == 3 && map.GetLevelPackedEntryCount(1) == 3 + fail_at - 1 &&
                Peer::ValueEntries(map, 1) == 6 && map.GetMemoryBreakdown().duplicate_entries == 0,
            "terminal partial fusion falsely settled its full precharge or success-only telemetry");
    for (size_t i = 0; i < resident.size(); ++i) {
        const auto old = map.GetByHash(resident[i]), input = map.GetByHash(incoming[i]);
        Require(std::find(old.begin(), old.end(), 1) != old.end() &&
                    std::find(input.begin(), input.end(), 0) != input.end(), "partial fusion lost a required witness");
    }
    std::cout << "PASS fused allocation chunk=" << fail_at << " ownerless=" << ownerless << '\n';
}
using Bytes = std::vector<uint8_t>;
Bytes Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    Require(bool(input), "cannot read retained authority");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
std::map<fs::path, Bytes> Files(const fs::path& path) {
    std::map<fs::path, Bytes> result;
    for (const auto& file : fs::directory_iterator(path)) {
        const auto name = file.path().filename().string();
        if (file.is_regular_file() && name.rfind("bucket-", 0) == 0 &&
            (file.path().extension() == ".sst" || file.path().extension() == ".trl" ||
             file.path().extension() == ".rmeta" || file.path().extension() == ".rmanifest" ||
             file.path().extension() == ".vpmeta" || file.path().extension() == ".marker" ||
             file.path().extension() == ".bmeta" || file.path().extension() == ".csmeta" ||
             name.find(".rfrag-") != std::string::npos)) result.emplace(file.path(), Read(file.path()));
    }
    return result;
}
void SameFiles(const std::map<fs::path, Bytes>& files) {
    for (const auto& [path, bytes] : files) Require(Read(path) == bytes, "terminal fusion changed durable recovery authority");
}
class Capture final : public Logger {
public:
    Capture() : Logger(LogLevel::Info) {
        Require(CreateStderrLogger(LogLevel::Info, &stderr_).ok(), "cannot create fixture diagnostic sink");
    }
    std::atomic<bool> streaming{false}, epoch{false}, bottom_epoch{false}, allocation{false};
private:
    Status Write(LogLevel level, std::string_view component, std::string_view message) override {
        if (message.find("[tiering] streaming-route-plan") != std::string_view::npos) streaming = true;
        if (message.find("[tiering] route-epoch pipeline") != std::string_view::npos) {
            epoch = true;
            if (message.find(" scope=bottom") != std::string_view::npos) bottom_epoch = true;
        }
        if (message.find("[trl-fused-destination-allocation]") != std::string_view::npos) allocation = true;
        return stderr_->Log(level, component, message);
    }
    std::shared_ptr<Logger> stderr_;
};
// Exact BaseConfig(data_dir, 4) and BaseLevels from test_geometric_deepening.
// This established native correctness fixture has WAL enabled and a stable
// singleton bottom; the public facade's rolling-bottom topology does not.
axiom::DatabaseConfig EpochConfig(const std::filesystem::path& data_dir,
                                 uint32_t k_general) {
    axiom::DatabaseConfig config;
    config.data_directory = data_dir.string();
    config.size_tiered = true;
    config.k_l0 = 2;
    config.k_general = k_general;
    config.l0_max_generations = 2;
    config.num_memtables = 1;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 64u << 10;
    config.memtable_expected_entry_bytes = 40;
    config.max_immutable_memtable_sets = 4;
    config.flush_backlog_slowdown_sets = 2;
    config.flush_backlog_stop_sets = 4;
    config.delayed_write_bytes_per_sec = 0;
    config.num_flush_threads = 2;
    config.num_flush_sort_threads = 1;
    config.num_compaction_threads = 2;
    config.merge_partitions = 1;
    config.trlmap_bit_space_power = 16;
    config.trlmap_lookahead_bits = 12;
    config.trlmap_widen_fill_ratio = 0.0;
    config.malloc_trim_interval_ms = 0;
    return config;
}

std::vector<axiom::TRLMap::LevelConfig> EpochLevels() {
    std::vector<axiom::TRLMap::LevelConfig> levels;
    auto add = [&](uint8_t value_bits, uint16_t lo, uint16_t hi) {
        axiom::TRLMap::LevelConfig cfg;
        cfg.bitSpacePower = 16;
        cfg.lookaheadBits = 12;
        cfg.valueBits = value_bits;
        cfg.valueMin = lo;
        cfg.valueMax = hi;
        levels.push_back(cfg);
    };
    add(1, 0, 1);    // L0 generation 0
    add(1, 2, 3);    // L0 generation 1
    add(2, 4, 7);    // tier 1: K=4
    add(1, 8, 9);    // tier 2: K=2, physically reserves 8..11
    add(0, 12, 12);  // stable bottom, physical generations 12..14
    return levels;
}

void PrepareEpoch(const fs::path& path, Model& model) {
    Require(fs::create_directory(path), "cannot create epoch fixture");
    {
        Database empty(EpochConfig(path, 4));
        empty.Shutdown();
    }
    // All files are constructed while the native database is closed. A single
    // complete source run is below K2; optional folds are disabled by the
    // unchanged BaseConfig default. No automatic claim can race reopen/pause.
    TRLMap map(EpochLevels(), 1, path.string(), false, 0.05);
    map.SetInsertDeltaCap(0);
    BucketIdAllocator allocator(path.string(), 14, {{0, 3}, {4, 7}, {8, 11}, {12, 14}});
    std::error_code error;
    Require(allocator.Load(error) && !error, "cannot load epoch allocator");
    uint64_t sequence = 1;
    Require(WriteRun(map, allocator, path, 3, 1, Consecutive(0, 3), 1, sequence, model) == 12,
            "epoch resident did not use stable route 12");
    Require(WriteRun(map, allocator, path, 2, 2, Consecutive(0, 6), 2, sequence, model) == 9,
            "epoch input did not use source route 9");
}

void Epoch(const fs::path& path) {
    const char* streaming = std::getenv("AXIOM_ROUTE_STREAMING");
    Require(!streaming || std::string_view(streaming) != "1", "epoch arm requires ordinary nonstreaming fixture mode");
    Model model;
    PrepareEpoch(path, model);
    auto config = EpochConfig(path, 4);
    Require(!config.rolling_bottom && !config.disable_wal && config.fold_idle_ms == 0,
            "established geometric WAL-on fixture configuration drifted");
    const auto diagnostic = std::make_shared<Capture>(); config.logger = diagnostic;
    auto database = std::make_unique<Database>(config);
    auto& native = *database;
    struct Drain {
        std::unique_ptr<Database>& db;
        ~Drain() { if (db) { db->BeginShutdown(); try { db->Shutdown(); } catch (...) {} } }
    } drain{database};
    Peer::Pause(native, true);
    Require(Peer::EpochReady(native), "epoch did not retain exact idle source/resident topology");
    auto* map = native.GetTRLMap();
    const auto bottom = map->GetLevelLayout().back().cfg;
    Require(bottom.valueMin == 12 && bottom.valueMax == 12 && bottom.lookaheadBits >= 3 &&
                map->GetLevelPackedEntryCount(3) == 6 && map->GetLevelPackedEntryCount(4) == 3,
            "epoch seed did not preserve its actual singleton resident and source witnesses");
    map->DrainInsertDelta();
    std::vector<uint64_t> hashes;
    for (size_t index = 0; index < 3; ++index) {
        const auto key = Key(index);
        hashes.push_back(map->HashOfKey(key.data(), key.size()));
    }
    map->RemoveRoutesByHashBatch(hashes.data(), hashes.size(), {bottom.valueMin});
    map->NotifyBucketCreatedCapped(bottom.valueMin, bottom.bitSpacePower + bottom.lookaheadBits - 3, false);
    map->PutHashBatch(hashes.data(), hashes.size(), bottom.valueMin);
    Require(map->BeginValueWidthRefresh(bottom.valueMin), "epoch fixture failed to establish real resident width debt");
    const auto wal_key = Key(6), refused_key = Key(7);
    const auto wal_value = Value(6, 3);
    WriteOptions write; write.sync = true;
    const auto acknowledged = native.Put(write, Slice(wal_key.data(), wal_key.size()),
                                        Slice(wal_value.data(), wal_value.size()));
    Require(acknowledged.ok(), "epoch synchronous WAL-only write was not acknowledged");
    model[6] = 3;
    const auto wal = Peer::Wal(native); const auto wal_before = Read(wal);
    Require(wal_before.size() > wal_frame::kPage, "epoch refusal has no acknowledged WAL frame");
    const auto sources = Files(path);
    Require(Peer::EpochReady(native), "WAL-only write changed the exact manual epoch inputs");
    diagnostic->epoch = false; diagnostic->bottom_epoch = false;
    Fault f; f.map = map; f.invocation = &Peer::Context(native); f.fail_at = 1;
    // Different real route domains may enter fusion concurrently. Refuse one
    // actual allocation globally, rather than each callback's local first one.
    f.single_refusal = true;
    {
        Observe observing(f);
        struct FaultDrain {
            Database& db;
            ~FaultDrain() { db.BeginShutdown(); try { db.Shutdown(); } catch (...) {} }
        } finish{native};
        int error = 0;
        try { (void)Peer::CompactEpoch(native); }
        catch (const IoShutdownError& failure) { error = failure.code().value(); }
        Require(error == ENOMEM && Peer::Context(native).error() == ENOMEM && Peer::Notified(native),
                "actual manual bottom epoch fused refusal did not notify native owner");
        Require(f.refused == 1 && f.matched_frames != 0 && !f.pinned_refusals &&
                    diagnostic->epoch && diagnostic->bottom_epoch && !diagnostic->streaming && diagnostic->allocation,
                "bottom epoch did not reach exact owned fused allocator origin");
        const auto expected = Status::FromError(std::error_code(ENOMEM, std::system_category()));
        const auto refused = native.Put({}, Slice(refused_key.data(), refused_key.size()), "never");
        Status closed;
        try { native.Shutdown(); }
        catch (const std::system_error& failure) { closed = Status::FromError(failure.code()); }
        Require(native.Resume().ToString() == expected.ToString() &&
                    refused.ToString() == expected.ToString() && closed.ToString() == expected.ToString() && Peer::Joined(native),
                "bottom epoch terminal error/Close changed failure or retained accepted tasks");
        const auto memory = native.GetRouteTransientMemoryStats();
        Require(memory.scratch_reserved_live_bytes == 0 && memory.map_transient_reserved_live_bytes == 0 &&
                    memory.map_debt_reserved_live_bytes > 0, "failed epoch released pending destination debt before map teardown");
        SameFiles(sources);
        const auto committed = Files(path);
        Require(std::any_of(committed.begin(), committed.end(), [&](const auto& file) {
            return file.first.extension() == ".sst" && sources.count(file.first) == 0;
        }), "bottom epoch mutation had no readable output authority");
        const auto wal_after = Read(wal);
        Require(wal_after.size() >= wal_before.size() && std::equal(wal_before.begin(), wal_before.end(), wal_after.begin()),
                "bottom epoch failure discarded acknowledged WAL prefix");
        Require(Peer::Retire(native), "bottom epoch map retirement did not settle retained debt");
        SameFiles(committed);
    }
    database.reset();
    Database reopened(EpochConfig(path, 4));
    const auto start = Key(0);
    std::vector<Database::ScanRecord> rows; std::error_code error;
    Require(reopened.Scan(start.data(), start.size(), model.size() + 1, rows, error) &&
                !error && rows.size() == model.size(), "bottom epoch recovery lost full acknowledged model");
    size_t row = 0;
    for (const auto& [index, generation] : model) {
        const auto key = Key(index);
        Require(std::equal(rows[row].key.begin(), rows[row].key.end(), key.begin(), key.end()) &&
                    rows[row].value == Value(index, generation), "bottom epoch recovery changed acknowledged value");
        ++row;
    }
    std::vector<uint8_t> absent;
    Require(!reopened.Get(refused_key.data(), refused_key.size(), absent, error) && !error,
            "bottom epoch refused write survived recovery");
    reopened.Shutdown();
    std::cout << "PASS actual manual native bottom epoch fused refusal retained source/output/WAL and reopened full model\n";
}
void Streaming(const fs::path& path) {
    // Identical explicit execution mode to young_run_fold's established fixture.
    ::setenv("AXIOM_PRETERMINAL_FOLD", "1", 1);
    ::setenv("AXIOM_FUSE_UPPER_COHORTS", "0", 1);
    ::setenv("AXIOM_EXACT_COHORT_CARRY", "0", 1);
    ::setenv("AXIOM_ROUTE_STREAMING", "1", 1);
    ::setenv("AXIOM_TRLMAP_LAZY_SEGS", "1", 1);
    Model model; Prepare(path, model); AddFeeders(path, 0, model);
    const auto sources = Files(path);
    auto config = Config(path); config.fold_idle_ms = 60000; // exact RunRound0 settings
    const auto diagnostic = std::make_shared<Capture>(); config.logger = diagnostic;
    auto database = std::make_unique<Database>(config);
    struct Drain {
        std::unique_ptr<Database>& db;
        ~Drain() {
            if (db) { db->BeginShutdown(); try { db->Shutdown(); } catch (...) {} }
        }
    } drain{database};
    Peer::Pause(*database, true);
    auto* map = database->GetTRLMap();
    const auto before = map->GetLevelLayout()[3].cfg;
    map->DrainInsertDelta();
    std::vector<uint64_t> hashes;
    for (size_t index = 0; index < kInitialResidentKeys; ++index) {
        const auto key = Key(index); hashes.push_back(map->HashOfKey(key.data(), key.size()));
    }
    map->RemoveRoutesByHashBatch(hashes.data(), hashes.size(), {12});
    Require(before.lookaheadBits >= 4, "fixture cannot establish selected-value width debt");
    map->NotifyBucketCreatedCapped(12, before.bitSpacePower + before.lookaheadBits - 3, false);
    map->PutHashBatch(hashes.data(), hashes.size(), 12);
    Require(map->GetValueWidth(12) + 3 == before.lookaheadBits, "selected-value width debt differs from original fixture");
    Fault f; f.map = map; f.invocation = &Peer::Context(*database); f.fail_at = 2; f.native = true;
    {
        Observe observing(f);
        struct FaultDrain {
            Database& db; Fault& f;
            ~FaultDrain() { f.Release(); db.BeginShutdown(); try { db.Shutdown(); } catch (...) {} }
        } fault_drain{*database, f};
        Peer::Pause(*database, false);
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        while (!Peer::Context(*database).error() && std::chrono::steady_clock::now() < deadline) {
            for (const auto range : {std::pair<size_t, size_t>{112, 288}, {kBottomKeys - 16, 48}}) {
                const auto key = Key(range.first);
                std::vector<Database::ScanRecord> rows; std::error_code error;
                (void)database->Scan(key.data(), key.size(), range.second, rows, error);
                Require(!error || error.value() == ENOMEM, "native scan trigger returned unrelated error");
            }
            std::this_thread::sleep_for(1ms);
        }
        Require(Peer::Context(*database).error() == ENOMEM && f.refused == 1 && f.partial_chunks == 1 &&
                    !f.pinned_refusals && !f.timed_out && f.held.load() && Peer::Pending(*database) != 0 &&
                    diagnostic->streaming && diagnostic->allocation,
                "actual streaming fused partial refusal/held accepted sibling not reached");
        auto closing = std::async(std::launch::async, [&] {
            try { database->Shutdown(); }
            catch (const std::system_error& error) { return error.code().value(); }
            return 0;
        });
        struct Join {
            Fault& f; std::future<int>& result;
            ~Join() { f.Release(); if (result.valid()) result.wait(); }
        } join{f, closing};
        Require(closing.wait_for(20ms) != std::future_status::ready,
                "native Close released borrowed callback before its accepted sibling joined");
        f.Release(); Require(closing.get() == ENOMEM, "joined Shutdown did not preserve exact fused ENOMEM");
        Require(Peer::Joined(*database) && Peer::Notified(*database) && !f.timed_out,
                "terminal native owner did not notify/join all callbacks");
        std::cerr << "[inline-failure-publication] width-acquisitions=" << f.width_freezes.load()
                  << " publications=" << f.failure_publications.load()
                  << " still-frozen=" << f.frozen_publications.load()
                  << " wrong-cause=" << f.wrong_publication_cause.load() << '\n';
        Require(f.width_freezes != 0 && f.failure_publications != 0 &&
                    f.frozen_publications == 0 && f.wrong_publication_cause == 0,
                "inline failure publication retained the caller width freeze or lost its cause");
        const auto memory = database->GetRouteTransientMemoryStats();
        Require(memory.scratch_reserved_live_bytes == 0 && memory.map_transient_reserved_live_bytes == 0 &&
                    memory.map_debt_reserved_live_bytes > 0 && memory.gate_reserved_peak_bytes <= kRouteLimit,
                "typed streaming partial failure released live destination debt or changed the gate bound");
        Require(!database->Resume().ok() && Peer::Context(*database).error() == ENOMEM,
                "Resume cleared partial fused publication");
        SameFiles(sources);
        const auto committed = Files(path);
        Require(std::any_of(committed.begin(), committed.end(), [&](const auto& file) {
            return file.first.extension() == ".sst" && sources.count(file.first) == 0;
        }), "accepted fusion had no readable output SST");
        Require(Peer::Retire(*database), "map teardown did not retire retained route/resident debt");
        SameFiles(committed);
    }
    database.reset();
    Database reopened(Config(path));
    const auto key = Key(0);
    std::vector<Database::ScanRecord> rows; std::error_code error;
    Require(reopened.Scan(key.data(), key.size(), model.size() + 1, rows, error) && !error && rows.size() == model.size(),
            "streaming partial fusion recovery lost model rows");
    size_t i = 0;
    for (const auto& [index, generation] : model) {
        const auto expected = Key(index);
        Require(std::equal(rows[i].key.begin(), rows[i].key.end(), expected.begin(), expected.end()) &&
                    rows[i].value == Value(index, generation), "streaming partial fusion recovery changed model");
        ++i;
    }
    reopened.Shutdown();
    std::cout << "PASS actual selected-stable streaming fusion retained debt through Close and reopened complete durable SST model (WAL disabled by original fixture)\n";
}
}
int main(int argc, char** argv) {
    char name[] = "/tmp/axiom-fused-allocation-XXXXXX";
    const char* root = ::mkdtemp(name); if (!root) return 2;
    try {
        Require(argc <= 2, "unexpected fused-allocation arguments");
        const std::string mode = argc == 2 ? argv[1] : "all";
        Require(mode == "all" || mode == "--direct" || mode == "--epoch" || mode == "--streaming", "unknown fused allocation mode");
        if (mode == "all" || mode == "--direct") {
            Direct(1, false); Direct(2, false); Direct(2, true);
        }
        if (mode == "all" || mode == "--epoch") Epoch(fs::path(root) / "epoch");
        if (mode == "all" || mode == "--streaming") Streaming(fs::path(root) / "streaming");
        fs::remove_all(root);
        std::cout << "PASS fused destination allocation failure mode=" << mode << '\n'; return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n'; return 1;
    }
}
