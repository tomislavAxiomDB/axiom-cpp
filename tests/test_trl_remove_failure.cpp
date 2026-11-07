#include "axiom/db.h"
#include "database.h"
#include "background_error_fixture.h"
#include "compaction.h"
#include "io_retry.h"
#include "trl_map.h"
#include "wal_frame.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <csignal>
#include <dlfcn.h>
#include <filesystem>
#include <iostream>
#include <fstream>
#include <map>
#include <unwind.h>
#include <new>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unordered_map>

namespace {
using namespace axiom;
enum class Fault { None, Allocation, Split, ThreadStart, Native };
std::atomic<Fault> fault{Fault::None};
std::atomic<unsigned> allocations{0}, refusals{0}, arrivals{0}, starts{0};
std::atomic<int> active_pins{0};
std::atomic<bool> observing{false}, start_refused{false}, start_wait_expired{false};
unsigned allocation_to_refuse = 0;
std::atomic<IoRetryContext*> native_owner{nullptr};
std::atomic<unsigned> removal_frames{0};
thread_local bool caller_lane = false, fail_next_allocation = false;
thread_local unsigned local_pins = 0;
std::mutex held_mutex;
std::condition_variable held_changed;
bool held = false, released = false;
void Require(bool okay, const char* why) { if (!okay) throw std::runtime_error(why); }
void Reset(Fault mode, unsigned nth = 0) {
    allocations = refusals = arrivals = starts = 0; active_pins = 0;
    start_refused = start_wait_expired = false;
    held = released = false; allocation_to_refuse = nth;
    fail_next_allocation = false; local_pins = 0;
    observing = true; fault.store(mode, std::memory_order_release);
}
void Disarm() { fault = Fault::None; observing = false; }
}
// This Linux/GCC fixture names the real existing member symbol only to
// compare unwind frame starts; it never calls through this signature. A
// changed ABI fails the fixture link instead of silently targeting Get.
extern "C" void removal_frame() asm(
    "_ZN5axiom6TRLMap27RemoveMatchingFromLevelSideERKNS0_10LevelStateEPPNS_5ChunkEPSt6atomicIhEjmRSt13unordered_mapItiSt4hashItESt8equal_toItESaISt4pairIKtiEEEPKNS0_14MigrationStateE");
namespace {
bool InRemovalFrame() noexcept {
    bool found = false;
    _Unwind_Backtrace([](_Unwind_Context* context, void* opaque) {
        if (_Unwind_GetRegionStart(context) == reinterpret_cast<_Unwind_Ptr>(&removal_frame)) {
            *static_cast<bool*>(opaque) = true; return _URC_END_OF_STACK;
        }
        return _URC_NO_REASON;
    }, &found);
    return found;
}
}
extern "C" void* __real__Znwm(std::size_t);
extern "C" void* __wrap__Znwm(std::size_t bytes) {
    bool refuse = false;
    if (local_pins != 0) {
        const auto mode = fault.load(std::memory_order_acquire);
        if (mode == Fault::Allocation) refuse = ++allocations == allocation_to_refuse;
        if (mode == Fault::Split && fail_next_allocation) {
            fail_next_allocation = false; refuse = true;
        }
    }
    if (fault.load(std::memory_order_acquire) == Fault::Native && local_pins != 0 &&
        axiom::current_io_retry_context == native_owner.load(std::memory_order_acquire) &&
        refusals.load(std::memory_order_acquire) == 0 && InRemovalFrame()) {
        ++removal_frames;
        unsigned expected = 0;
        if (refusals.compare_exchange_strong(expected, 1)) throw std::bad_alloc();
    }
    if (refuse) { ++refusals; throw std::bad_alloc(); }
    return __real__Znwm(bytes);
}
extern "C" void* __real_rinne_pin_and_translate_v14(uint64_t);
extern "C" void __real_rinne_release_v14(uint64_t);
extern "C" void* __wrap_rinne_pin_and_translate_v14(uint64_t handle) {
    void* bytes = __real_rinne_pin_and_translate_v14(handle);
    if (observing.load(std::memory_order_acquire)) {
        ++local_pins; ++active_pins;
        const auto mode = fault.load(std::memory_order_acquire);
        if ((mode == Fault::Split || mode == Fault::ThreadStart) && !caller_lane && local_pins == 1) {
            const unsigned arrived = arrivals.fetch_add(1);
            if (arrived == 0) {
                std::unique_lock<std::mutex> lock(held_mutex);
                held = true; held_changed.notify_all();
                held_changed.wait(lock, [] { return released; });
            } else if (arrived == 1 && mode == Fault::Split) fail_next_allocation = true;
        }
    }
    return bytes;
}
extern "C" void __wrap_rinne_release_v14(uint64_t handle) {
    if (observing.load(std::memory_order_acquire)) { --local_pins; --active_pins; }
    __real_rinne_release_v14(handle);
}
extern "C" int pthread_create(pthread_t* thread, const pthread_attr_t* attributes,
                                void* (*entry)(void*), void* argument) noexcept {
    using Create = int (*)(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
    static const auto real = reinterpret_cast<Create>(::dlsym(RTLD_NEXT, "pthread_create"));
    if (!real) return EAGAIN;
    const bool armed = fault.load(std::memory_order_acquire) == Fault::ThreadStart && caller_lane;
    if (armed && starts.fetch_add(1) == 1) { start_refused = true; return EAGAIN; }
    const int result = real(thread, attributes, entry, argument);
    if (armed && result == 0) {
        std::unique_lock<std::mutex> lock(held_mutex);
        if (!held_changed.wait_for(lock, std::chrono::seconds(10), [] { return held; }))
            start_wait_expired = true;
    }
    return result;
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
        auto& level = map.layout_->levels[0];
        auto* chunk = TRLMap::LoadLevelChunk(level, level.baseChunk + index);
        if (!chunk) throw std::runtime_error("fixture chunk has no source authority");
        return *chunk;
    }
    static Image Save(TRLMap& map, size_t index = 0) {
        auto& chunk = At(map, index);
        Image image{chunk.bitmap, chunk.entries_handle, chunk.elementCount,
                    TrlChunkEntriesCapacity(chunk), {},
                    map.layout_->levels[0].storage->lock_bitmap[index].load() == 0};
        if (image.handle) {
            auto* bytes = static_cast<const uint8_t*>(__real_rinne_pin_and_translate_v14(
                TrlEntriesRuntimeHandle(image.handle)));
            image.bytes.assign(bytes, bytes + image.capacity);
            __real_rinne_release_v14(TrlEntriesRuntimeHandle(image.handle));
        }
        return image;
    }
    static void Insert(TRLMap& map, uint64_t hash, uint16_t value) {
        map.InsertFromHash(hash, value, false, {});
    }
    static void Remove(TRLMap& map, uint64_t hash, std::unordered_map<uint16_t, int>& request) {
        // These direct scalar fixtures own a stationary, worker-free map.
        // Public split removal below exercises the real RCU/worker envelope.
        map.RemoveMatchingFromLevel(*map.layout_, 0, hash, request);
    }
    static IoRetryContext& Context(DB& db) { return db.NativeForTesting()->shutdown_io_; }
    static void Pause(DB& db, bool pause) {
        auto& native = *db.NativeForTesting();
        {
            std::lock_guard<std::mutex> lock(native.compacting_mutex_);
            native.manual_compaction_active_.store(pause, std::memory_order_release);
        }
        native.compaction_cv_.notify_all();
        if (pause) {
            std::unique_lock<std::mutex> lock(native.compaction_cv_mutex_);
            native.compaction_cv_.wait(lock, [&] { return native.CompactionQuiescent(); });
            native.trl_map_->StopLevelLoadWorkers();
        }
    }
    static bool CompleteSources(DB& db) { return db.NativeForTesting()->L0GenerationReadyOnDisk(); }
    static void DirectNativeRemoval(DB& db) {
        auto& native = *db.NativeForTesting();
        // Reuse the established direct exact-provenance caller protocol from
        // test_compaction_error_boundary. Automatic L0->bottom epochs retire
        // whole source domains and intentionally never call scalar removal.
        if (!native.manual_compaction_active_.load() || native.in_flight_compactions_.load() ||
            native.active_compaction_work_.load() || native.in_flight_flushes_.load())
            throw std::runtime_error("direct removal fixture still has a source producer");
        const auto runs = native.bucket_id_allocator_->GetCompleteRunsInTier(0);
        if (runs.size() != native.config_.k_l0 || native.bucket_id_allocator_->NumTiers() < 3)
            throw std::runtime_error("direct removal fixture has no full native source cohort");
        int source_level = -1;
        for (const auto& level : native.trl_map_->GetLevelLayout()) {
            if (std::all_of(runs.begin(), runs.end(), [&](const auto& run) {
                return run.id >= level.cfg.valueMin && run.id <= level.cfg.valueMax;
            })) source_level = static_cast<int>(level.levelIdx);
        }
        if (source_level < 0) throw std::runtime_error("native source route identities differ");
        std::vector<std::string> inputs;
        for (const auto& run : runs) inputs.push_back(BucketIdAllocator::BucketIdToString(run.id));
        IoRetryJob job(native.shutdown_io_);
        IoRetryScope scope(&native.shutdown_io_, &job);
        std::error_code error;
        try {
            const auto output = CompactRuns(native.config_.data_directory, inputs,
                native.bucket_id_allocator_.get(), native.config_.pages_before_flush,
                native.config_.chunk_num_pages, native.config_.zstd_compression_level,
                native.config_.align_small_records, native.trl_map_.get(), error,
                1, native.config_.k_general, nullptr, source_level, -1,
                [](const std::string&) { return true; }, native.config_.merge_partitions);
            (void)output;
            throw std::runtime_error("direct exact-provenance scalar removal unexpectedly completed");
        } catch (const IoShutdownError& failure) {
            // The actual primitive must latch its immutable native owner.
            // CompactRuns has joined every borrower before this direct caller
            // delivers the error to the native notification/Close boundary.
            if (native.shutdown_io_.error() != failure.code().value() || !native.shutdown_io_.closing())
                throw std::runtime_error("scalar allocation failed without latching its actual owner");
            native.NotifyShutdownIoFailure();
            throw;
        }
    }
    static bool DirectOutputRegistered(DB& db) {
        auto& native = *db.NativeForTesting();
        const auto outputs = native.bucket_id_allocator_->GetCompleteRunsInTier(1);
        if (outputs.size() != 1 ||
            native.bucket_id_allocator_->GetCompleteRunsInTier(0).size() != native.config_.k_l0) return false;
        BucketMetadata image;
        return !image.load_from_disk(native.config_.data_directory,
            BucketIdAllocator::BucketIdToString(outputs.front().id)) && !image.sstable_ids.empty();
    }
    static std::string Wal(DB& db) {
        auto& native = *db.NativeForTesting();
        std::lock_guard<std::mutex> lock(native.wal_mutex_); return native.current_wal_file_path_;
    }
    static bool Joined(DB& db) {
        const auto& native = *db.NativeForTesting();
        if (!native.shutdown_complete_.load() || native.in_flight_compactions_.load() ||
            native.in_flight_flushes_.load() || native.active_compaction_work_.load() ||
            native.shutdown_io_.retrying_requests()) return false;
        for (const auto& worker : native.flush_threads_) if (worker.joinable()) return false;
        for (const auto& worker : native.compaction_threads_) if (worker.joinable()) return false;
        return !native.wal_drain_thread_.joinable() && !native.wal_sync_thread_.joinable() &&
            !native.wal_retire_thread_.joinable() && !native.memtable_prepare_thread_.joinable();
    }
    enum class Damage { Empty, Null, ValueWidth, MissingRun, Unterminated };
    class Damaged {
    public:
        Damaged(TRLMap& map, Damage damage) : map_(map), before_(Save(map)),
            widths_(map.layout_->levels[0].value_widths) {
            auto& chunk = At(map, 0);
            if (damage == Damage::Empty) chunk.elementCount = 0;
            if (damage == Damage::Null) chunk.entries_handle = 0;
            if (damage == Damage::ValueWidth) map.layout_->levels[0].value_widths.resize(1);
            if (damage == Damage::MissingRun) { chunk.bitmap[0] |= 2; query = uint64_t{1} << (64 - map.layout_->levels[0].cfg.bitSpacePower); }
            if (damage == Damage::Unterminated) {
                auto* bytes = static_cast<uint8_t*>(__real_rinne_pin_and_translate_v14(TrlEntriesRuntimeHandle(chunk.entries_handle)));
                bytes[0] &= ~uint8_t{1};
                __real_rinne_release_v14(TrlEntriesRuntimeHandle(chunk.entries_handle));
            }
        }
        ~Damaged() {
            auto& level = map_.layout_->levels[0];
            auto& chunk = At(map_, 0);
            // No concurrent map owners exist. Restore only fixture damage
            // after the test has recorded lock/pin observations.
            chunk.bitmap = before_.bitmap; chunk.entries_handle = before_.handle;
            chunk.elementCount = before_.count; level.value_widths.swap(widths_);
            auto* bytes = static_cast<uint8_t*>(__real_rinne_pin_and_translate_v14(TrlEntriesRuntimeHandle(chunk.entries_handle)));
            std::copy(before_.bytes.begin(), before_.bytes.end(), bytes);
            __real_rinne_release_v14(TrlEntriesRuntimeHandle(chunk.entries_handle));
        }
        uint64_t query = 0;
    private:
        TRLMap& map_; Image before_; std::vector<uint8_t> widths_;
    };
};
}
namespace {
using Peer = ShutdownTestPeer;
namespace fs = std::filesystem;
std::vector<TRLMap::LevelConfig> Layout(unsigned chunks = 1) {
    TRLMap::LevelConfig level;
    level.bitSpacePower = kTrlSlotsPerChunkLog2 + (chunks == 8 ? 3 : chunks == 2 ? 1 : 0);
    level.lookaheadBits = 8; level.valueBits = 2; level.valueMin = 0; level.valueMax = 3;
    return {level};
}
uint64_t Hash(size_t slot, unsigned chunks = 1) { return uint64_t{slot} << (64 - Layout(chunks)[0].bitSpacePower); }
int Error(const std::function<void()>& operation) {
    try { operation(); }
    catch (const IoShutdownError& error) { return error.code().value(); }
    return 0;
}
void Owner(IoRetryContext& owner, IoRetryContext& unrelated, int expected) {
    Require(owner.error() == expected && owner.closing() &&
                owner.Resume() == IoRetryContext::ResumeResult::kTerminal,
            "removal failure did not preserve permanent owner error");
    Require(!unrelated.error() && !unrelated.closing(), "removal poisoned an unrelated ambient owner");
}
void Allocation(bool standalone) {
    unsigned reached = 0;
    for (unsigned nth = 1; nth <= 32; ++nth) {
        IoRetryContext owner, unrelated;
        owner.SetAbortOnInvariantViolation(true); unrelated.SetAbortOnInvariantViolation(true);
        TRLMap map(Layout(), 1, "", false, 0, 0, 0, {}, standalone ? nullptr : &owner);
        for (unsigned i = 0; i < 3; ++i) Peer::Insert(map, 0, 1);
        Peer::Insert(map, 0, 2);
        // Initialize existing validation diagnostics before the fault. This
        // no-match removal allocates no selection/scratch while pinned.
        std::unordered_map<uint16_t, int> miss{{3, 1}}; Peer::Remove(map, 0, miss);
        const auto before = Peer::Save(map);
        const auto routes_before = map.GetByHash(0);
        std::unordered_map<uint16_t, int> wanted{{1, 3}};
        const auto original_request = wanted;
        Reset(Fault::Allocation, nth);
        int error;
        { IoRetryScope ambient(&unrelated); error = Error([&] { Peer::Remove(map, 0, wanted); }); }
        const int pins = active_pins.load(); const auto refused = refusals.load(); Disarm();
        const auto after = Peer::Save(map);
        Require(after.unlocked && pins == 0, "scalar removal retained a lock or pin");
        if (!refused) {
            Require(error == 0 && after.count == 1 && wanted.at(1) == 0 &&
                        map.GetLevelPackedEntryCount(0) == 1 && map.GetByHash(0) == std::vector<uint16_t>{2},
                    "successful removal lost its retained route or exact count");
            Require(reached >= 6, "fixture did not visit selection, set and kept-run allocations");
            return;
        }
        ++reached;
        Require(refused == 1 && error == ENOMEM && before.Same(after) && wanted == original_request &&
                    map.GetLevelPackedEntryCount(0) == 4,
                "allocation refusal changed packed authority or consumed request counts");
        if (!standalone) Owner(owner, unrelated, ENOMEM);
        else Require(!owner.error() && !unrelated.error(), "standalone removal adopted unrelated context");
        Require(map.GetByHash(0) == routes_before, "allocation refusal changed readable routes");
    }
    throw std::runtime_error("preparation allocation sweep exceeded bounded fixture");
}
void Invariant(Peer::Damage damage, bool aborting = false) {
    IoRetryContext owner, unrelated;
    owner.SetAbortOnInvariantViolation(aborting); unrelated.SetAbortOnInvariantViolation(true);
    TRLMap map(Layout(), 1, "", false, 0, 0, 0, {}, &owner);
    Peer::Insert(map, 0, 1);
    std::unordered_map<uint16_t, int> wanted{{1, 1}};
    {
        Peer::Damaged damaged(map, damage);
        Reset(Fault::None);
        int error;
        { IoRetryScope ambient(&unrelated); error = Error([&] { Peer::Remove(map, damaged.query, wanted); }); }
        const int pins = active_pins.load(); Disarm();
        Require(error == EILSEQ && Peer::Save(map).unlocked && pins == 0 && wanted.at(1) == 1 &&
                    map.GetLevelPackedEntryCount(0) == 1,
                "scalar invariant did not preserve lock/pin/request/count ownership");
        Owner(owner, unrelated, EILSEQ);
    }
    Require(map.GetByHash(0) == std::vector<uint16_t>{1}, "fixture did not restore source authority");
}
void Partial() {
    IoRetryContext owner;
    TRLMap map(Layout(2), 1, "", false, 0, 0, 0, {}, &owner);
    Peer::Insert(map, Hash(0, 2), 1); Peer::Insert(map, Hash(kTrlSlotsPerChunk, 2), 1);
    std::unordered_map<uint16_t, int> request{{1, 2}};
    Peer::Remove(map, Hash(0, 2), request);
    const auto retained = Peer::Save(map, 1);
    Reset(Fault::Allocation, 1);
    const int error = Error([&] { Peer::Remove(map, Hash(kTrlSlotsPerChunk, 2), request); });
    const int pins = active_pins.load(); Disarm();
    Require(error == ENOMEM && pins == 0 && request.at(1) == 1 && Peer::Save(map, 0).count == 0 &&
                retained.Same(Peer::Save(map, 1)) && Peer::Save(map, 1).unlocked && map.GetLevelPackedEntryCount(0) == 1,
            "failed scalar removal rolled back or miscounted an earlier completed chunk");
}
void Split(bool refuse_start) {
    IoRetryContext owner, unrelated;
    unrelated.SetAbortOnInvariantViolation(true);
    TRLMap map(Layout(8), 1, "", false, 0, 0, 0, {}, &owner);
    // Keep the production 32768-item threshold. Each of four lanes starts
    // with one scalar chunk, then an existing dense chunk of 8191 routes.
    constexpr size_t per_lane = 8192;
    std::vector<std::vector<uint64_t>> hashes(1);
    for (size_t lane = 0; lane < 4; ++lane) {
        hashes[0].push_back(Hash(2 * lane * kTrlSlotsPerChunk, 8));
        hashes[0].insert(hashes[0].end(), per_lane - 1, Hash((2 * lane + 1) * kTrlSlotsPerChunk, 8));
    }
    map.PutHashBatch(hashes[0].data(), hashes[0].size(), 1);
    const std::vector<uint16_t> values{1};
    Reset(refuse_start ? Fault::ThreadStart : Fault::Split);
    auto result = std::async(std::launch::async, [&] {
        caller_lane = true;
        IoRetryScope ambient(&unrelated);
        return Error([&] { map.RemoveRoutesByHashBatchesIncremental(hashes, values); });
    });
    struct Release {
        std::future<int>& result;
        ~Release() {
            { std::lock_guard<std::mutex> lock(held_mutex); released = true; }
            held_changed.notify_all(); if (result.valid()) result.wait(); Disarm();
        }
    } release{result};
    background_fixture::Wait([&] { return refuse_start ? start_refused.load() : refusals.load() != 0; },
                            "split did not reach actual allocator/thread-start refusal");
    { std::lock_guard<std::mutex> lock(held_mutex); Require(held && !released, "split did not retain accepted sibling"); }
    Require(result.wait_for(std::chrono::seconds(0)) != std::future_status::ready,
            "removal returned before accepted sibling released its packed source");
    { std::lock_guard<std::mutex> lock(held_mutex); released = true; } held_changed.notify_all();
    Require(result.wait_for(std::chrono::seconds(10)) == std::future_status::ready, "removal split did not join");
    const int expected = refuse_start ? EAGAIN : ENOMEM;
    Require(result.get() == expected && !start_wait_expired && (!refuse_start || starts == 2),
            "removal changed its failure or did not retain exactly one started prefix");
    const int pins = active_pins.load(); Disarm();
    uint64_t packed = 0;
    for (size_t lane = 0; lane < 4; ++lane) {
        const auto scalar = Peer::Save(map, lane * 2), dense = Peer::Save(map, lane * 2 + 1);
        Require(scalar.unlocked && dense.unlocked &&
                    ((scalar.count == 0 && dense.count == 0) || (scalar.count == 1 && dense.count == per_lane - 1)),
                "split lost a partial lane or retained chunk ownership");
        packed += scalar.count + dense.count;
    }
    Require(pins == 0 && packed == (refuse_start ? 3 : 1) * per_lane &&
                map.GetLevelPackedEntryCount(0) == packed,
            "split did not preserve exact completed-lane packed count");
    Owner(owner, unrelated, expected);
}
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
void Exact(const Status& status) {
    Require(status.IsIOError() && status.message() == std::error_code(ENOMEM, std::system_category()).message(),
            "native removal did not preserve exact ENOMEM");
}
std::vector<uint8_t> Bytes(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    Require(bool(input), "cannot read native recovery authority");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
class Capture final : public Logger {
public:
    Capture() : Logger(LogLevel::Info) {}
    std::atomic<bool> removal{false};
private:
    Status Write(LogLevel, std::string_view, std::string_view message) override {
        if (message.find("[trl-remove-preparation-allocation]") != std::string_view::npos) removal = true;
        std::cerr << message;
        return {};
    }
};
void Native(const fs::path& root) {
    auto options = background_fixture::Options();
    auto logger = std::make_shared<Capture>(); options.logger = logger;
    std::unique_ptr<DB> db, independent;
    const auto path = root / "native";
    Ok(DB::Open(options, path.string(), &db));
    Ok(DB::Open(background_fixture::Options(), (root / "independent").string(), &independent));
    Peer::Pause(*db, true);
    struct Drain {
        DB& db; bool active = true;
        ~Drain() {
            if (!active) return;
            Disarm(); native_owner = nullptr;
            db.BeginShutdown(); (void)db.Close();
        }
    } drain{*db};
    std::map<std::string, std::string> model;
    // The existing correctness geometry is unchanged. Three records per run
    // give the exact-provenance native caller scalar groups below threshold8.
    for (unsigned round = 0; round < 2; ++round) {
        for (unsigned i = 0; i < 3; ++i) {
            const auto key = "native-key-" + std::to_string(i);
            const auto value = "round-" + std::to_string(round);
            Ok(db->Put({}, key, value)); model[key] = value;
        }
        Ok(db->SyncWAL()); Ok(db->Flush());
    }
    Require(Peer::CompleteSources(*db), "native removal has no completed source cohort");
    Ok(db->Put({}, "wal-retained", "acknowledged")); model["wal-retained"] = "acknowledged";
    Ok(db->SyncWAL());
    std::map<fs::path, std::vector<uint8_t>> sources;
    for (const auto& file : fs::directory_iterator(path))
        if (file.path().extension() == ".sst" || file.path().extension() == ".trl")
            sources.emplace(file.path(), Bytes(file.path()));
    Require(sources.size() >= 2, "native removal has no durable source pair");
    const auto wal = Peer::Wal(*db); const auto wal_before = Bytes(wal);
    Require(wal_before.size() > wal_frame::kPage, "native removal has no retained acknowledged WAL frame");
    (void)InRemovalFrame(); // resolve unwind machinery before arming any fault
    native_owner = &Peer::Context(*db); removal_frames = 0;
    Reset(Fault::Native);
    Require(Error([&] { Peer::DirectNativeRemoval(*db); }) == ENOMEM &&
                Peer::Context(*db).error() == ENOMEM && refusals == 1 && removal_frames >= 1 && logger->removal,
            "direct native exact-provenance call did not reach actual scalar removal preparation");
    Require(Peer::DirectOutputRegistered(*db), "scalar removal ran without registered output and retained input authority");
    std::map<fs::path, std::vector<uint8_t>> output_files;
    for (const auto& file : fs::directory_iterator(path)) {
        const auto name = file.path().filename().string();
        if (!file.is_regular_file() || name.rfind("bucket-", 0) != 0 || sources.count(file.path()) != 0) continue;
        if (file.path().extension() == ".sst" || file.path().extension() == ".trl" ||
            file.path().extension() == ".rmeta" || file.path().extension() == ".rmanifest" ||
            file.path().extension() == ".vpmeta" || file.path().extension() == ".marker" ||
            file.path().extension() == ".bmeta" || file.path().extension() == ".csmeta" ||
            name.find(".rfrag-") != std::string::npos) output_files.emplace(file.path(), Bytes(file.path()));
    }
    Require(std::any_of(output_files.begin(), output_files.end(), [](const auto& file) {
        return file.first.extension() == ".sst";
    }), "scalar allocation failure lost its already registered new output");
    Exact(db->Resume()); Exact(db->Put({}, "refused", "never"));
    Ok(independent->Put({}, "healthy", "independent")); Ok(independent->SyncWAL());
    Exact(db->Close()); Require(Peer::Joined(*db), "native removal left accepted borrowers alive");
    const int pins = active_pins.load(); Disarm(); native_owner = nullptr; drain.active = false;
    Require(pins == 0, "native removal retained a packed entries pin");
    for (const auto& [file, bytes] : sources)
        Require(Bytes(file) == bytes, "native removal changed or retired source authority");
    for (const auto& [file, bytes] : output_files)
        Require(Bytes(file) == bytes, "native Close changed registered output authority");
    const auto wal_after = Bytes(wal);
    Require(wal_after.size() >= wal_before.size() && std::equal(wal_before.begin(), wal_before.end(), wal_after.begin()),
            "native removal changed acknowledged WAL authority");
    db.reset();
    for (const auto& [file, bytes] : output_files)
        Require(Bytes(file) == bytes, "terminal map destruction changed committed recovery authority");
    Ok(DB::Open(options, path.string(), &db));
    for (const auto& [key, expected] : model) {
        std::vector<uint8_t> value; Ok(db->Get({}, key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "native reopen lost acknowledged value");
    }
    std::map<std::string, std::string> actual;
    auto iterator = db->NewIterator();
    for (iterator->SeekToFirst(); iterator->Valid(); iterator->Next())
        actual.emplace(iterator->key().ToString(), iterator->value().ToString());
    Ok(iterator->status()); Require(actual == model, "native reopen differs from full retained model");
    iterator.reset(); Ok(db->Resume()); Ok(db->Close()); Ok(independent->Close());
    std::cout << "PASS direct native exact-provenance scalar allocation failure preserves registered output/source/WAL and full model\n";
}
void OptIn() {
    int pipefd[2]; Require(::pipe(pipefd) == 0, "diagnostic pipe failed");
    const std::string executable = fs::read_symlink("/proc/self/exe").string();
    const pid_t child = ::fork(); Require(child >= 0, "fork failed");
    if (child == 0) {
        ::close(pipefd[0]);
        if (::dup2(pipefd[1], STDERR_FILENO) < 0) _exit(92);
        ::close(pipefd[1]);
        ::execl(executable.c_str(), executable.c_str(), "--abort", nullptr); _exit(93);
    }
    ::close(pipefd[1]);
    std::string diagnostic; char buffer[4096];
    for (;;) {
        const auto count = ::read(pipefd[0], buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        Require(count >= 0, "child diagnostic read failed");
        if (!count) break;
        diagnostic.append(buffer, static_cast<size_t>(count));
    }
    ::close(pipefd[0]);
    int status = 0;
    while (::waitpid(child, &status, 0) < 0) Require(errno == EINTR, "waitpid failed");
    std::cerr << diagnostic; // retain child sanitizer evidence even on expected abort
    Require(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT &&
                diagnostic.find("[trl-remove-occupied-slot-without-entries] invariant violation") != std::string::npos,
            "opt-in actual removal invariant did not abort at the intended boundary");
}
}
int main(int argc, char** argv) {
    char pattern[] = "/tmp/axiom-trl-remove-failure-XXXXXX";
    const char* directory = ::mkdtemp(pattern); if (!directory) return 2;
    try {
        if (argc == 2 && std::string(argv[1]) == "--abort") {
            const rlimit limit{0, 0}; (void)::setrlimit(RLIMIT_CORE, &limit);
            Invariant(Peer::Damage::Empty, true); return 91;
        }
        Require(argc <= 2, "unexpected fixture arguments");
        const std::string mode = argc == 2 ? argv[1] : "all";
        Require(mode == "all" || mode == "--scalar" || mode == "--split" || mode == "--native",
                "unknown fixture mode");
        if (mode == "all" || mode == "--scalar") {
            Allocation(false); Allocation(true); Partial();
            for (const auto damage : {Peer::Damage::Empty, Peer::Damage::Null, Peer::Damage::ValueWidth,
                                      Peer::Damage::MissingRun, Peer::Damage::Unterminated}) Invariant(damage);
            OptIn();
        }
        if (mode == "all" || mode == "--split") { Split(false); Split(true); }
        if (mode == "all" || mode == "--native") Native(directory);
        fs::remove_all(directory);
        std::cout << "PASS TRL removal allocation/invariant ownership and recovery mode=" << mode << '\n';
        return 0;
    } catch (const std::exception& error) {
        Disarm(); std::cerr << "FAIL " << error.what() << " evidence=" << directory << '\n'; return 1;
    }
}
