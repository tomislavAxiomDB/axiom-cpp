#include "axiom/db.h"
#include "background_error_fixture.h"
#include "compaction.h"
#include "database.h"
#include "trl_map.h"
#include "wal_frame.h"

#include <algorithm>
#include <array>
#include <condition_variable>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unwind.h>

namespace {
using namespace axiom;
namespace fs = std::filesystem;
using namespace std::chrono_literals;
void Require(bool okay, const char* reason) { if (!okay) throw std::runtime_error(reason); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
std::atomic<bool> observing{false}, split{false}, refuse_shrink{false}, refuse_fallback{false};
std::atomic<int> pins{0};
std::atomic<unsigned> shrinks{0}, refusals{0}, arrivals{0};
std::atomic<bool> pinned_realloc{false};
thread_local unsigned local_pins = 0;
thread_local bool caller_lane = false;
std::mutex hold_mutex;
std::condition_variable hold_changed;
bool held = false, released = false;
void Release() { { std::lock_guard<std::mutex> lock(hold_mutex); released = true; } hold_changed.notify_all(); }
void Reset() {
    pins = shrinks = refusals = arrivals = 0;
    pinned_realloc = split = refuse_shrink = refuse_fallback = false;
    held = released = false; local_pins = 0; observing = true;
}
void Disarm() { observing = split = refuse_shrink = refuse_fallback = false; }
}
// Address-only ABI contract for the existing dense helper; the fixture never
// calls this alias. Actual map allocation refusal must be in its stack.
extern "C" void dense_frame() asm(
    "_ZN5axiom6TRLMap28RemoveMatchingBatchFromLevelERKNS0_6LayoutEjRKSt6vectorItSaItEERS4_INS0_15RemoveBatchItemENS_18MmapLargeAllocatorIS9_EEEbbmmbPKNS0_10LevelStateE");
namespace {
bool InDense() noexcept {
    bool found = false;
    _Unwind_Backtrace([](_Unwind_Context* context, void* opaque) {
        if (_Unwind_GetRegionStart(context) == reinterpret_cast<_Unwind_Ptr>(&dense_frame)) {
            *static_cast<bool*>(opaque) = true; return _URC_END_OF_STACK;
        }
        return _URC_NO_REASON;
    }, &found);
    return found;
}
}
extern "C" void* __real__Znwm(size_t);
extern "C" void* __wrap__Znwm(size_t bytes) {
    if (refuse_fallback.load() && InDense() && refuse_fallback.exchange(false)) {
        ++refusals; throw std::bad_alloc();
    }
    return __real__Znwm(bytes);
}
extern "C" void* __real_rinne_pin_and_translate_v14(uint64_t);
extern "C" void __real_rinne_release_v14(uint64_t);
extern "C" uint64_t __real_rinne_hrealloc(uint64_t, size_t);
extern "C" void* __wrap_rinne_pin_and_translate_v14(uint64_t handle) {
    auto* result = __real_rinne_pin_and_translate_v14(handle);
    if (observing.load()) {
        ++local_pins; ++pins;
        if (split.load() && !caller_lane && local_pins == 1 && arrivals.fetch_add(1) == 0) {
            std::unique_lock<std::mutex> lock(hold_mutex);
            held = true; hold_changed.notify_all();
            hold_changed.wait(lock, [] { return released; });
        }
    }
    return result;
}
extern "C" void __wrap_rinne_release_v14(uint64_t handle) {
    if (observing.load()) { --local_pins; --pins; }
    __real_rinne_release_v14(handle);
}
extern "C" uint64_t __wrap_rinne_hrealloc(uint64_t handle, size_t bytes) {
    if (observing.load()) {
        ++shrinks;
        if (local_pins) pinned_realloc = true;
        if (refuse_shrink.load()) { ++refusals; return 0; }
    }
    return __real_rinne_hrealloc(handle, bytes);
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
    };
    static Chunk& At(TRLMap& map, size_t chunk = 0) {
        auto& level = map.layout_->levels[0];
        auto* ptr = TRLMap::LoadLevelChunk(level, level.baseChunk + chunk);
        if (!ptr) throw std::runtime_error("missing fixture chunk");
        return *ptr;
    }
    static Image Save(TRLMap& map, size_t index = 0) {
        auto& chunk = At(map, index);
        Image result{chunk.bitmap, chunk.entries_handle, chunk.elementCount,
                     TrlChunkEntriesCapacity(chunk), {}, map.layout_->levels[0].storage->lock_bitmap[index].load() == 0};
        if (result.handle) {
            auto* bytes = static_cast<uint8_t*>(__real_rinne_pin_and_translate_v14(TrlEntriesRuntimeHandle(result.handle)));
            result.bytes.assign(bytes, bytes + result.capacity);
            __real_rinne_release_v14(TrlEntriesRuntimeHandle(result.handle));
        }
        return result;
    }
    static void Batch(TRLMap& map, const std::vector<uint64_t>& hashes, bool refresh = false) {
        // The fixture's stationary map has no governor. Public split and
        // refresh cases below additionally exercise the real outer leases.
        TRLMap::RemoveBatchItems items;
        for (auto hash : hashes) items.push_back({hash, 0});
        const std::vector<uint16_t> values{1};
        map.RemoveMatchingBatchFromLevel(*map.layout_, 0, values, items, true, refresh, 0, items.size(), true);
    }
    enum class Damage { Empty, Handle, Extent, Value, Width, End, Epoch };
    class Damaged {
    public:
        Damaged(TRLMap& map, Damage kind, size_t chunk = 0)
            : map_(map), index_(chunk), before_(Save(map, chunk)), widths_(map.layout_->levels[0].value_widths),
              config_(map.layout_->levels[0].cfg) {
            auto& data = At(map, index_);
            if (kind == Damage::Empty) data.elementCount = 0;
            if (kind == Damage::Handle) data.entries_handle = 0;
            if (kind == Damage::Extent)
                data.elementCount = static_cast<uint32_t>(before_.capacity * 8 / map.layout_->levels[0].bitsPerEntry + 1);
            if (kind == Damage::Value) map.layout_->levels[0].value_widths.resize(1);
            if (kind == Damage::Width) map.layout_->levels[0].value_widths[1] = 9;
            if (kind == Damage::Epoch) map.layout_->levels[0].cfg.alt_width_active = false;
            if (kind == Damage::End) ClearLastEnd(map, data);
        }
        ~Damaged() {
            auto& data = At(map_, index_);
            // All asserted failures retain this chunk's handle. Never attach
            // an old freed handle if an unexpected successful mutation grew it.
            if (data.entries_handle != before_.handle && data.entries_handle != 0) return;
            data.bitmap = before_.bitmap; data.entries_handle = before_.handle;
            data.elementCount = before_.count; TrlChunkSetEntriesCapacity(data, before_.capacity);
            map_.layout_->levels[0].value_widths.swap(widths_);
            map_.layout_->levels[0].cfg = config_;
            auto* bytes = static_cast<uint8_t*>(__real_rinne_pin_and_translate_v14(TrlEntriesRuntimeHandle(before_.handle)));
            std::copy(before_.bytes.begin(), before_.bytes.end(), bytes);
            __real_rinne_release_v14(TrlEntriesRuntimeHandle(before_.handle));
        }
    private:
        TRLMap& map_; size_t index_; Image before_; std::vector<uint8_t> widths_; TRLMap::LevelConfig config_;
    };
    static void ClearLastEnd(TRLMap& map, Chunk& chunk) {
        const size_t offset = static_cast<size_t>(chunk.elementCount - 1) * map.layout_->levels[0].bitsPerEntry;
        auto* bytes = static_cast<uint8_t*>(__real_rinne_pin_and_translate_v14(TrlEntriesRuntimeHandle(chunk.entries_handle)));
        bytes[offset / 8] &= static_cast<uint8_t>(~(1u << (offset % 8)));
        __real_rinne_release_v14(TrlEntriesRuntimeHandle(chunk.entries_handle));
    }
    static IoRetryContext& Context(DB& db) { return db.NativeForTesting()->shutdown_io_; }
    static void Pause(DB& db, bool pause) {
        auto& n = *db.NativeForTesting();
        { std::lock_guard<std::mutex> lock(n.compacting_mutex_); n.manual_compaction_active_ = pause; }
        n.compaction_cv_.notify_all();
        if (pause) {
            std::unique_lock<std::mutex> lock(n.compaction_cv_mutex_);
            n.compaction_cv_.wait(lock, [&] { return n.CompactionQuiescent(); });
            n.trl_map_->StopLevelLoadWorkers();
        }
    }
    static void DamageNative(DB& db) {
        auto& map = *db.NativeForTesting()->trl_map_;
        auto& level = map.layout_->levels[0];
        for (uint64_t i = 0; i < level.chunkCount; ++i) {
            auto* chunk = TRLMap::LoadLevelChunk(level, level.baseChunk + i);
            if (chunk && chunk->elementCount >= 8) { ClearLastEnd(map, *chunk); return; }
        }
        throw std::runtime_error("native fixture did not form a dense source chunk");
    }
    static bool CompleteSources(DB& db) { return db.NativeForTesting()->L0GenerationReadyOnDisk(); }
    static void DirectRetirement(DB& db) {
        auto& native = *db.NativeForTesting();
        // Automatic bottom compaction retires complete source domains without
        // decoding individual packed runs. Exercise ordinary exact retirement
        // using the established direct-native caller protocol instead: real
        // paused source owners, configured geometry, and no fragment callbacks.
        if (!native.manual_compaction_active_.load() || native.in_flight_compactions_.load() ||
            native.active_compaction_work_.load() || native.in_flight_flushes_.load())
            throw std::runtime_error("direct dense fixture still has a source producer");
        native.trl_map_->StopLevelLoadWorkers();
        const auto runs = native.bucket_id_allocator_->GetCompleteRunsInTier(0);
        if (runs.size() != native.config_.k_l0)
            throw std::runtime_error("direct dense fixture has no complete source cohort");
        int source_level = -1;
        for (const auto& level : native.trl_map_->GetLevelLayout())
            if (std::all_of(runs.begin(), runs.end(), [&](const auto& run) {
                    return run.id >= level.cfg.valueMin && run.id <= level.cfg.valueMax;
                })) source_level = static_cast<int>(level.levelIdx);
        if (source_level != 0 || native.bucket_id_allocator_->NumTiers() < 3)
            throw std::runtime_error("direct dense fixture source routing level differs");
        std::vector<std::string> inputs;
        for (const auto& run : runs)
            inputs.push_back(BucketIdAllocator::BucketIdToString(run.id));
        IoRetryJob retry_job(native.shutdown_io_);
        IoRetryScope scope(&native.shutdown_io_, &retry_job);
        std::error_code error;
        try {
            const auto result = CompactRuns(native.config_.data_directory, inputs,
                native.bucket_id_allocator_.get(), native.config_.pages_before_flush,
                native.config_.chunk_num_pages, native.config_.zstd_compression_level,
                native.config_.align_small_records, native.trl_map_.get(), error,
                1, native.config_.k_general, nullptr, source_level, -1,
                [](const std::string&) { return true; }, native.config_.merge_partitions);
            (void)result;
            throw std::runtime_error("damaged dense source unexpectedly committed");
        } catch (const IoShutdownError&) {
            // CompactRuns has joined its borrowers and released local locks.
            // Hand the typed result back to this paused real database owner.
            native.NotifyShutdownIoFailure();
            throw;
        }
    }
    static bool DirectOutputRegistered(DB& db) {
        auto& native = *db.NativeForTesting();
        const auto outputs = native.bucket_id_allocator_->GetCompleteRunsInTier(1);
        if (outputs.size() != 1 ||
            native.bucket_id_allocator_->GetCompleteRunsInTier(0).size() != native.config_.k_l0)
            return false;
        BucketMetadata output;
        return !output.load_from_disk(native.config_.data_directory,
            BucketIdAllocator::BucketIdToString(outputs.front().id)) && !output.sstable_ids.empty();
    }
    static std::string Wal(DB& db) {
        auto& n = *db.NativeForTesting(); std::lock_guard<std::mutex> lock(n.wal_mutex_); return n.current_wal_file_path_;
    }
    static bool Joined(DB& db) {
        const auto& n = *db.NativeForTesting();
        if (!n.shutdown_complete_.load() || n.in_flight_flushes_.load() || n.in_flight_compactions_.load() || n.active_compaction_work_.load()) return false;
        for (const auto& t : n.flush_threads_) if (t.joinable()) return false;
        for (const auto& t : n.compaction_threads_) if (t.joinable()) return false;
        return !n.wal_drain_thread_.joinable() && !n.wal_sync_thread_.joinable() && !n.wal_retire_thread_.joinable() && !n.memtable_prepare_thread_.joinable();
    }
};
}
namespace {
using Peer = ShutdownTestPeer;
std::vector<TRLMap::LevelConfig> Layout(unsigned chunks = 1) {
    TRLMap::LevelConfig level;
    level.bitSpacePower = kTrlSlotsPerChunkLog2 + (chunks == 4 ? 2 : 0);
    level.lookaheadBits = 8; level.valueBits = 2; level.valueMin = 0; level.valueMax = 3;
    return {level};
}
uint64_t Hash(size_t slot, unsigned chunks = 1) { return uint64_t{slot} << (64 - Layout(chunks)[0].bitSpacePower); }
int Error(const std::function<void()>& action) { try { action(); } catch (const IoShutdownError& e) { return e.code().value(); } return 0; }
void Owner(IoRetryContext& owner, IoRetryContext& other, int error) {
    Require(owner.error() == error && owner.Resume() == IoRetryContext::ResumeResult::kTerminal,
            "dense failure did not retain permanent native cause");
    Require(!other.error() && !other.closing(), "dense failure poisoned an unrelated owner");
}
void Invariant(Peer::Damage damage, bool refresh = false, bool abort_policy = false, bool ownerless = false) {
    IoRetryContext owner, other; owner.SetAbortOnInvariantViolation(abort_policy); other.SetAbortOnInvariantViolation(true);
    TRLMap map(Layout(), 1, "", false, 0, 0, 0, {}, ownerless ? nullptr : &owner); map.SetInsertDeltaCap(0);
    if (refresh) map.NotifyBucketCreatedCapped(1, kTrlSlotsPerChunkLog2 + 4);
    std::vector<uint64_t> hashes(16, Hash(0)); map.PutHashBatch(hashes.data(), hashes.size(), 1);
    if (refresh) Require(map.BeginValueWidthRefresh(1), "refresh epoch setup failed");
    // Every identical insertion is a separate packed source witness. Reads
    // preserve that multiplicity, including through a live width refresh.
    const auto original_routes = map.GetByHash(Hash(0));
    const auto original = Peer::Save(map);
    Require(original_routes == std::vector<uint16_t>(hashes.size(), 1) &&
                original.count == hashes.size() && map.GetLevelPackedEntryCount(0) == hashes.size(),
            "dense invariant fixture did not retain every original source witness");
    {
        Peer::Damaged corrupt(map, damage);
        Reset(); IoRetryScope unrelated(&other);
        const int result = Error([&] { Peer::Batch(map, hashes, refresh); });
        const int pinned = pins; Disarm();
        Require(result == EILSEQ && pinned == 0 && Peer::Save(map).unlocked,
                "dense invariant failed to return Corruption with unlocked/unpinned owner");
        if (ownerless) Require(!owner.error() && !other.error() && !other.closing(), "ownerless dense failure adopted ambient policy");
        else Owner(owner, other, EILSEQ);
    }
    const auto restored = Peer::Save(map);
    Require(map.GetByHash(Hash(0)) == original_routes &&
                restored.bitmap == original.bitmap && restored.handle == original.handle &&
                restored.count == original.count && restored.capacity == original.capacity &&
                restored.bytes == original.bytes && restored.unlocked &&
                map.GetLevelPackedEntryCount(0) == hashes.size(),
            "fixture repair lost its original route multiplicity or physical image");
}
void Shrink(bool refuse) {
    TRLMap map(Layout()); map.SetInsertDeltaCap(0);
    std::vector<uint64_t> inserted(256, Hash(0)); map.PutHashBatch(inserted.data(), inserted.size(), 1);
    const auto before = Peer::Save(map);
    std::vector<uint64_t> remove(240, Hash(0));
    Reset(); refuse_shrink = refuse;
    Peer::Batch(map, remove);
    const auto after = Peer::Save(map); const int pinned = pins; Disarm();
    Require(shrinks > 0 && !pinned_realloc && pinned == 0 && after.unlocked && after.count == 16 && map.GetLevelPackedEntryCount(0) == 16,
            "dense removal did not release its pin before optional shrink");
    if (refuse) Require(refusals > 0 && after.handle == before.handle && after.capacity == before.capacity,
                        "optional shrink refusal discarded the live handle");
    Require(map.GetByHash(Hash(0)) == std::vector<uint16_t>(inserted.size() - remove.size(), 1),
            "successful dense shrink lost survivor multiplicity");
}
void FallbackAllocation() {
    IoRetryContext owner, other; owner.SetAbortOnInvariantViolation(true); other.SetAbortOnInvariantViolation(true);
    TRLMap map(Layout(), 1, "", false, 0, 0, 0, {}, &owner); map.SetInsertDeltaCap(0);
    std::vector<uint64_t> hashes{Hash(0)}; map.PutHashBatch(hashes.data(), hashes.size(), 1);
    const auto before = Peer::Save(map); (void)InDense();
    Reset(); refuse_fallback = true; IoRetryScope unrelated(&other);
    const int result = Error([&] { Peer::Batch(map, hashes); });
    const int pinned = pins; Disarm(); const auto after = Peer::Save(map);
    Require(result == ENOMEM && refusals == 1 && pinned == 0 && after.unlocked && before.bytes == after.bytes && before.bitmap == after.bitmap && before.count == after.count,
            "fallback preparation refusal changed route bytes or retained an owner");
    Owner(owner, other, ENOMEM);
}
void Split() {
    IoRetryContext owner, other;
    TRLMap map(Layout(4), 1, "", false, 0, 0, 0, {}, &owner); map.SetInsertDeltaCap(0);
    std::vector<std::vector<uint64_t>> hashes(1);
    for (unsigned i = 0; i < 4; ++i) hashes[0].insert(hashes[0].end(), 8192, Hash(i * kTrlSlotsPerChunk, 4));
    map.PutHashBatch(hashes[0].data(), hashes[0].size(), 1);
    Peer::Damaged corrupt(map, Peer::Damage::Handle, 2);
    Reset(); split = true;
    auto result = std::async(std::launch::async, [&] {
        caller_lane = true; IoRetryScope unrelated(&other);
        return Error([&] { map.RemoveRoutesByHashBatchesIncremental(hashes, {1}); });
    });
    struct Drain { std::future<int>& future; ~Drain() { Release(); if (future.valid()) future.wait(); Disarm(); } } drain{result};
    background_fixture::Wait([&] { std::lock_guard<std::mutex> lock(hold_mutex); return held; }, "no accepted dense sibling retained a real entries pin");
    background_fixture::Wait([&] { return owner.error() == EILSEQ; }, "dense split did not reach the damaged source chunk");
    Require(result.wait_for(0s) != std::future_status::ready, "dense split returned before joining accepted sibling");
    Release(); Require(result.wait_for(10s) == std::future_status::ready && result.get() == EILSEQ, "dense split lost terminal result");
    Require(pins == 0 && !pinned_realloc && map.GetLevelPackedEntryCount(0) == 8192, "dense split lost completed-chunk settlement or pins");
    for (unsigned i = 0; i < 4; ++i) Require(Peer::Save(map, i).unlocked, "dense split retained a chunk lock");
    Owner(owner, other, EILSEQ);
}
std::vector<uint8_t> Bytes(const fs::path& path) {
    std::ifstream input(path, std::ios::binary); Require(bool(input), "missing durable recovery authority");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
class Capture final : public Logger {
public:
    Capture() : Logger(LogLevel::Info) {}
    std::atomic<bool> dense{false};
private:
    Status Write(LogLevel, std::string_view, std::string_view text) override {
        if (text.find("[trl-dense-remove-stream-underrun]") != std::string_view::npos ||
            text.find("[trl-dense-remove-pre-validation]") != std::string_view::npos) dense = true;
        std::cerr << text; return {};
    }
};
void Native(const fs::path& root) {
    auto options = background_fixture::Options(); auto logger = std::make_shared<Capture>(); options.logger = logger;
    std::unique_ptr<DB> db, independent;
    const auto path = root / "native";
    Ok(DB::Open(options, path.string(), &db)); Ok(DB::Open(background_fixture::Options(), (root / "independent").string(), &independent));
    Peer::Pause(*db, true);
    struct Drain { DB& db; bool active = true; ~Drain() { if (active) { db.BeginShutdown(); (void)db.Close(); Disarm(); } } } drain{*db};
    std::map<std::string, std::string> model;
    for (unsigned round = 0; round < 2; ++round) {
        for (unsigned i = 0; i < 128; ++i) {
            const auto key = "key-" + std::to_string(i), value = "round-" + std::to_string(round);
            Ok(db->Put({}, key, value)); model[key] = value;
        }
        Ok(db->SyncWAL()); Ok(db->Flush());
    }
    Require(Peer::CompleteSources(*db), "dense native fixture has no complete source cohort");
    Ok(db->Put({}, "wal-retained", "acknowledged")); model["wal-retained"] = "acknowledged"; Ok(db->SyncWAL());
    std::map<fs::path, std::vector<uint8_t>> sources;
    for (const auto& file : fs::directory_iterator(path))
        if (file.path().extension() == ".sst") sources.emplace(file.path(), Bytes(file.path()));
    Require(sources.size() >= 2, "dense native fixture has no durable source cohort");
    const auto wal = Peer::Wal(*db); const auto prefix = Bytes(wal);
    Require(prefix.size() > wal_frame::kPage, "dense native fixture lacks an acknowledged WAL frame");
    Peer::DamageNative(*db); Reset();
    Require(Error([&] { Peer::DirectRetirement(*db); }) == EILSEQ &&
                Peer::Context(*db).error() == EILSEQ && logger->dense,
            "direct native compaction did not report the actual dense invariant");
    Require(Peer::DirectOutputRegistered(*db),
            "direct dense retirement failed before readable output/source coexistence");
    std::map<fs::path, std::vector<uint8_t>> outputs;
    for (const auto& file : fs::directory_iterator(path))
        if (file.path().extension() == ".sst" && sources.count(file.path()) == 0)
            outputs.emplace(file.path(), Bytes(file.path()));
    Require(!outputs.empty(), "direct dense retirement has no published output SST");
    Require(db->Resume().IsCorruption() && db->Put({}, "refused", "never").IsCorruption(), "terminal dense failure admitted mutation/resume");
    Ok(independent->Put({}, "healthy", "independent"));
    Require(db->Close().IsCorruption() && Peer::Joined(*db), "dense native failure did not join Close");
    Require(pins == 0, "dense native Close retained an entries pin"); Disarm(); drain.active = false;
    for (const auto& [file, bytes] : sources) Require(Bytes(file) == bytes, "dense failure changed/retired durable source data");
    for (const auto& [file, bytes] : outputs) Require(Bytes(file) == bytes, "dense Close changed registered output data");
    const auto after = Bytes(wal);
    Require(after.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), after.begin()), "dense failure changed retained WAL authority");
    // The terminal map is discarded only after joined Close. Recovery rebuilds
    // its routes from the unchanged durable inputs, not damaged memory.
    db.reset(); Ok(DB::Open(options, path.string(), &db));
    for (const auto& [key, expected] : model) {
        std::vector<uint8_t> value; Ok(db->Get({}, key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "dense recovery lost acknowledged value");
    }
    std::map<std::string, std::string> found; auto iterator = db->NewIterator();
    for (iterator->SeekToFirst(); iterator->Valid(); iterator->Next()) found.emplace(iterator->key().ToString(), iterator->value().ToString());
    Ok(iterator->status()); Require(found == model, "dense recovery iterator differs"); iterator.reset();
    Ok(db->Close()); Ok(independent->Close());
    std::cout << "PASS direct native dense retirement retained source/output/WAL and reopened full model\n";
}
void OptIn(const char* executable) {
    int pipefd[2]; Require(::pipe(pipefd) == 0, "diagnostic pipe failed");
    const pid_t child = ::fork(); Require(child >= 0, "fork failed");
    if (child == 0) {
        ::close(pipefd[0]);
        if (::dup2(pipefd[1], STDERR_FILENO) < 0) _exit(92);
        ::close(pipefd[1]); ::execl(executable, executable, "--abort", nullptr); _exit(91);
    }
    ::close(pipefd[1]); std::string diagnostic; char buffer[4096];
    for (;;) {
        const auto count = ::read(pipefd[0], buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        Require(count >= 0, "child diagnostic read failed");
        if (count == 0) break;
        diagnostic.append(buffer, static_cast<size_t>(count));
    }
    ::close(pipefd[0]); std::cerr << diagnostic; // preserve child sanitizer evidence
    int status = 0; while (::waitpid(child, &status, 0) < 0) Require(errno == EINTR, "waitpid failed");
    Require(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT &&
            diagnostic.find("[trl-dense-remove-occupied-slot-without-entries] invariant violation") != std::string::npos,
            "explicit dense invariant abort policy missed the intended failure");
}
}
int main(int argc, char** argv) {
    char pattern[] = "/tmp/axiom-dense-remove-XXXXXX"; const char* directory = ::mkdtemp(pattern); if (!directory) return 2;
    try {
        const std::string mode = argc == 2 ? argv[1] : "--all";
        if (mode == "--abort") {
            const rlimit limit{0, 0}; (void)::setrlimit(RLIMIT_CORE, &limit);
            Invariant(Peer::Damage::Empty, false, true); return 91;
        }
        Require(mode == "--all" || mode == "--checks" || mode == "--split" || mode == "--native", "unknown dense fixture mode");
        if (mode == "--all" || mode == "--checks") {
            for (auto kind : {Peer::Damage::Empty, Peer::Damage::Handle, Peer::Damage::Extent, Peer::Damage::Value, Peer::Damage::Width, Peer::Damage::End}) Invariant(kind);
            Invariant(Peer::Damage::Empty, false, false, true);
            Invariant(Peer::Damage::Epoch, true); Invariant(Peer::Damage::End, true);
            FallbackAllocation(); Shrink(false); Shrink(true);
            OptIn(fs::read_symlink("/proc/self/exe").c_str());
        }
        if (mode == "--all" || mode == "--split") Split();
        if (mode == "--all" || mode == "--native") Native(directory);
        fs::remove_all(directory); std::cout << "PASS dense removal ownership, refresh and native recovery " << mode << '\n'; return 0;
    } catch (const std::exception& error) {
        Release(); Disarm(); std::cerr << "FAIL " << error.what() << " fixture=" << directory << '\n'; return 1;
    }
}
