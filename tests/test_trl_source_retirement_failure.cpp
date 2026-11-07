#include "axiom/db.h"
#include "background_error_fixture.h"
#include "compaction_executor.h"
#include "compaction_route_pipeline.h"
#include "database.h"
#include "trl_map.h"
#include "wal_frame.h"

#include <array>
#include <condition_variable>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sys/resource.h>
#include <sys/wait.h>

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
        std::vector<Image> result;
        const auto& state = map.layout_->levels.at(level);
        for (uint64_t i = 0; i < state.chunkCount; ++i) {
            Image image;
            if (const auto* chunk = TRLMap::LoadLevelChunk(state, state.baseChunk + i)) {
                image.bitmap = chunk->bitmap; image.handle = chunk->entries_handle;
                image.count = chunk->elementCount; image.capacity = TrlChunkEntriesCapacity(*chunk);
                if (image.handle) {
                    const auto runtime = TrlEntriesRuntimeHandle(image.handle);
                    const auto* bytes = static_cast<const uint8_t*>(rinne_pin_and_translate_v14(runtime));
                    try { image.bytes.assign(bytes, bytes + image.capacity); }
                    catch (...) { rinne_release_v14(runtime); throw; }
                    rinne_release_v14(runtime);
                }
            }
            result.push_back(std::move(image));
        }
        return result;
    }
    static bool Unlocked(TRLMap& map) {
        for (const auto& level : map.layout_->levels)
            for (uint64_t i = 0; i < level.chunkCount; ++i)
                if (level.storage->lock_bitmap[i].load() != 0) return false;
        return true;
    }
    static bool Epoch(TRLMap& map, bool held) {
        return map.published_source_retirement_refs_[0].load() == (held ? 1u : 0u) &&
            map.level_writers_[0].load() == (held ? TRLMap::kLevelWritersClosed : 0u);
    }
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
    static bool Sources(DB& db) { return Native(db).L0GenerationReadyOnDisk(); }
    static bool Notified(DB& db) {
        auto& native = Native(db);
        return native.shutdown_flag_.load() && native.RoutingStateRequiresReopen();
    }
    static std::string Wal(DB& db) {
        auto& native = Native(db);
        std::lock_guard<std::mutex> lock(native.wal_mutex_); return native.current_wal_file_path_;
    }
    static bool Joined(DB& db) {
        auto& native = Native(db);
        if (!native.shutdown_complete_.load() || native.in_flight_compactions_.load() ||
            native.in_flight_flushes_.load() || native.active_compaction_work_.load() ||
            native.compaction_executor_->route_pipeline()->pending_tasks() || native.shutdown_io_.retrying_requests()) return false;
        for (const auto& worker : native.compaction_threads_) if (worker.joinable()) return false;
        for (const auto& worker : native.flush_threads_) if (worker.joinable()) return false;
        return !native.wal_drain_thread_.joinable() && !native.wal_sync_thread_.joinable() &&
            !native.wal_retire_thread_.joinable() && !native.memtable_prepare_thread_.joinable();
    }
    static auto Memory(DB& db) { return Native(db).compaction_executor_->route_pipeline()->GetRouteMemoryStats(); }
    static bool FinalRetirement(DB& db) {
        auto& native = Native(db);
        if (!Joined(db)) return false;
        native.RetireTerminalRouting();
        const auto memory = Memory(db);
        return !native.trl_map_ && native.terminal_compaction_memory_.empty() &&
            memory.scratch_reserved_live_bytes == 0 && memory.map_debt_reserved_live_bytes == 0 &&
            memory.map_transient_reserved_live_bytes == 0;
    }
};
}
namespace {
using namespace axiom;
using Peer = ShutdownTestPeer;
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
using Model = std::map<std::string, std::string>;
void Require(bool value, const char* why) { if (!value) throw std::runtime_error(why); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
void Corruption(const Status& status) {
    const auto expected = Status::FromError(std::error_code(EILSEQ, std::system_category()));
    Require(status.code() == expected.code() && status.message() == expected.message(), "source retirement lost exact EILSEQ");
}
template<class F> int Error(F&& action) {
    try { action(); } catch (const IoShutdownError& error) { return error.code().value(); }
    return 0;
}
struct Fault {
    TRLMap* map = nullptr;
    IoRetryContext* invocation = nullptr;
    bool parallel = false;
    std::atomic<unsigned> refused{0}, calls{0};
    std::atomic<uint64_t> failed_domain{UINT64_MAX};
    std::atomic<unsigned> repeated_failure{0};
    std::atomic<bool> timed_out{false};
    std::string directory;
    std::map<fs::path, Bytes> durable_files;
    std::mutex mutex;
    std::condition_variable changed;
    bool held = false, released = false;
    void Release() { { std::lock_guard<std::mutex> lock(mutex); released = true; } changed.notify_all(); }
};
std::atomic<Fault*> current{nullptr};
struct Observe {
    explicit Observe(Fault& fault) : fault_(fault) { Require(!current.exchange(&fault), "overlapping source retirement fixture"); }
    ~Observe() { fault_.Release(); current = nullptr; }
    Fault& fault_;
};
}

// Linker-only corruption of the exact expected provenance count. The real
// primitive still proves the complete resident domain and performs its own
// policy/error transition. Production sources contain no injection branch.
extern "C" uint64_t RealRetire(axiom::TRLMap*, axiom::TRLMap::PublishedSourceRetirementEpoch&,
    unsigned, uint64_t, uint64_t, uint64_t)
    asm("__real__ZN5axiom6TRLMap32RetirePublishedRouteSourceDomainERNS0_30PublishedSourceRetirementEpochEjmmm");
extern "C" uint64_t WrappedRetire(axiom::TRLMap*, axiom::TRLMap::PublishedSourceRetirementEpoch&,
    unsigned, uint64_t, uint64_t, uint64_t)
    asm("__wrap__ZN5axiom6TRLMap32RetirePublishedRouteSourceDomainERNS0_30PublishedSourceRetirementEpochEjmmm");
extern "C" uint64_t WrappedRetire(axiom::TRLMap* map, axiom::TRLMap::PublishedSourceRetirementEpoch& epoch,
    unsigned bits, uint64_t domain, uint64_t expected, uint64_t duplicates) {
    auto* fault = current.load();
    if (!fault || fault->map != map || axiom::current_io_retry_context != fault->invocation)
        return RealRetire(map, epoch, bits, domain, expected, duplicates);
    ++fault->calls;
    if (fault->parallel && domain == 0) {
        const auto result = RealRetire(map, epoch, bits, domain, expected, duplicates);
        std::unique_lock<std::mutex> lock(fault->mutex);
        fault->held = true; fault->changed.notify_all();
        if (!fault->changed.wait_for(lock, std::chrono::seconds(10), [&] { return fault->released; })) fault->timed_out = true;
        return result;
    }
    if (fault->parallel) {
        std::unique_lock<std::mutex> lock(fault->mutex);
        if (!fault->changed.wait_for(lock, std::chrono::seconds(10), [&] { return fault->held; })) {
            fault->timed_out = true; throw std::runtime_error("source sibling was not accepted");
        }
    }
    if (fault->failed_domain.load() == domain) ++fault->repeated_failure;
    unsigned no_failure = 0;
    if (expected != UINT64_MAX && (fault->parallel || expected != 0) &&
        fault->refused.compare_exchange_strong(no_failure, 1)) {
        fault->failed_domain = domain;
        // All producers have joined before an epoch schedules retirement.
        // Capture the already readable output and retained source authority;
        // failure after this point must not make either disappear.
        if (!fault->directory.empty()) {
            for (const auto& entry : fs::directory_iterator(fault->directory)) {
                const auto name = entry.path().filename().string(), extension = entry.path().extension().string();
                if (name.rfind("bucket-", 0) != 0 || !entry.is_regular_file()) continue;
                if (extension != ".sst" && extension != ".trl" && extension != ".marker" &&
                    extension != ".rmeta" && extension != ".rmanifest" && extension != ".vpmeta" &&
                    extension != ".bmeta" && extension != ".csmeta" && name.find(".rfrag-") == std::string::npos &&
                    name.find(".rdel-") == std::string::npos) continue;
                std::ifstream input(entry.path(), std::ios::binary);
                Require(bool(input), "cannot capture committed retirement authority");
                fault->durable_files.emplace(entry.path(), Bytes(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()));
            }
        }
        return RealRetire(map, epoch, bits, domain, expected + 1, duplicates);
    }
    return RealRetire(map, epoch, bits, domain, expected, duplicates);
}

namespace {
std::vector<TRLMap::LevelConfig> Layout() {
    TRLMap::LevelConfig source;
    source.bitSpacePower = 14; source.lookaheadBits = 4; source.valueBits = 0;
    source.valueMin = source.valueMax = 0;
    auto destination = source; destination.valueMin = destination.valueMax = 1;
    return {source, destination}; // existing four-domain frontier fixture geometry
}
const std::vector<uint64_t> hashes{0x1000000000001234ULL, 0x5000000000005678ULL,
    0x9000000000009abcULL, 0xd00000000000def0ULL};
void Seed(TRLMap& map) {
    auto source = hashes; map.SetInsertDeltaCap(0); map.PutHashBatch(source.data(), source.size(), 0);
    std::vector<uint8_t> masks(source.size(), 1);
    auto freeze = map.AcquireSweepWidthFreeze();
    const auto stats = map.RelocatePublishedHashBatchWidthFrozen(source.data(), masks.data(), source.size(), 1, 1, {0}, 0);
    Require(stats.inserted_routes == 4 && stats.deferred_routes == 4, "fixture has no real deferred source debt");
}
void Direct(bool parallel, bool ownerless = false, bool aborting = false) {
    IoRetryContext owner, unrelated;
    owner.SetAbortOnInvariantViolation(aborting); unrelated.SetAbortOnInvariantViolation(true);
    TRLMap map(Layout(), 1, "", false, 0, 0, 0, {}, ownerless ? nullptr : &owner);
    Seed(map); auto epoch = map.BeginPublishedRouteSourceRetirement(0);
    Require(Peer::Epoch(map, true), "source epoch did not retain gate/geometry");
    if (!parallel) {
        Require(map.RetirePublishedRouteSourceDomain(*epoch, 2, 0, 1, 1) == 1, "healthy prior domain did not retire");
        const auto source = Peer::Images(map, 0), destination = Peer::Images(map, 1);
        IoRetryScope ambient(&unrelated);
        const auto error = Error([&] { (void)map.RetirePublishedRouteSourceDomain(*epoch, 2, 1, 2, 1); });
        Require(error == EILSEQ && source == Peer::Images(map, 0) && destination == Peer::Images(map, 1),
                "failed complete-domain proof changed packed authority");
        Require(!unrelated.error() && !unrelated.closing() && (ownerless ? !owner.error() : owner.error() == EILSEQ),
                "source invariant selected unrelated ambient policy/owner");
    } else {
        CompactionRoutePipeline pipeline(2);
        Fault fault; fault.map = &map; fault.invocation = &owner; fault.parallel = true;
        Observe observe(fault);
        CompactionRoutePipeline::BatchHandle batch;
        { IoRetryScope scope(&owner); batch = pipeline.CreateBatch(); }
        struct TaskDrain {
            Fault& fault; CompactionRoutePipeline& pipeline; CompactionRoutePipeline::BatchHandle& batch;
            ~TaskDrain() { fault.Release(); try { pipeline.Wait(batch); } catch (...) {} }
        } tasks{fault, pipeline, batch};
        pipeline.Submit(batch, [&] { (void)map.RetirePublishedRouteSourceDomain(*epoch, 2, 0, 1, 1); });
        pipeline.Submit(batch, [&] { (void)map.RetirePublishedRouteSourceDomain(*epoch, 2, 1, 1, 1); });
        auto result = std::async(std::launch::async, [&] { return Error([&] { pipeline.Wait(batch); }); });
        struct Join { Fault& fault; std::future<int>& result; ~Join() { fault.Release(); if (result.valid()) result.wait(); } } join{fault, result};
        background_fixture::Wait([&] { return owner.error() == EILSEQ && fault.refused == 1; }, "parallel source mismatch was not reached");
        Require(result.wait_for(std::chrono::seconds(0)) != std::future_status::ready && Peer::Epoch(map, true),
                "retirement error escaped before accepted callback/epoch borrow joined");
        fault.Release(); Require(result.get() == EILSEQ && !fault.timed_out && fault.calls == 2, "retirement siblings did not drain exactly once");
        Require(pipeline.pending_tasks() == 0, "retirement pipeline retained accepted work");
    }
    Require(Peer::Unlocked(map) && map.GetLevelPackedEntryCount(0) == 3 && map.GetLevelPackedEntryCount(1) == 4 &&
                map.GetMemoryBreakdown().duplicate_entries == 3, "failed source domain changed exact packed count/duplicate debt");
    map.FinishPublishedRouteSourceRetirement(*epoch); epoch.reset();
    Require(Peer::Epoch(map, false) && Peer::Unlocked(map), "drained epoch retained its writer gate/geometry pin");
    for (size_t i = 0; i < hashes.size(); ++i) {
        const auto values = map.GetByHash(hashes[i]);
        Require(std::find(values.begin(), values.end(), 1) != values.end() &&
                    (std::find(values.begin(), values.end(), 0) != values.end()) == (i != 0),
                "failure discarded the failed source domain or a published destination");
    }
}
Bytes Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary); Require(bool(input), "cannot read durable source authority");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
void Check(DB& db, const Model& model) {
    for (const auto& [key, expected] : model) {
        Bytes value; Ok(db.Get({}, key, &value)); Require(std::string(value.begin(), value.end()) == expected, "retirement recovery lost acknowledged value");
    }
    Model actual; auto cursor = db.NewIterator();
    for (cursor->SeekToFirst(); cursor->Valid(); cursor->Next()) actual.emplace(cursor->key().ToString(), cursor->value().ToString());
    Ok(cursor->status()); Require(actual == model, "retirement recovery full model differs");
}
void Native(const fs::path& path) {
    const char* streaming = std::getenv("AXIOM_ROUTE_STREAMING");
    Require(!streaming || std::string_view(streaming) != "1", "source-domain fixture requires its ordinary epoch mode");
    std::unique_ptr<DB> db, independent;
    Ok(DB::Open(background_fixture::Options(), path.string(), &db));
    Ok(DB::Open(background_fixture::Options(), path.string() + "-independent", &independent));
    Peer::Pause(*db, true);
    struct Drain { DB& db; bool active = true; ~Drain() { if (active) { db.BeginShutdown(); (void)db.Close(); } } } drain{*db};
    Model model;
    for (unsigned round = 0; round < 2; ++round) {
        for (unsigned i = 0; i < 3; ++i) {
            const auto key = "key-" + std::to_string(i), value = "round-" + std::to_string(round);
            Ok(db->Put({}, key, value)); model[key] = value;
        }
        Ok(db->Flush());
    }
    Require(Peer::Sources(*db), "native retirement fixture has no complete source cohort");
    std::map<fs::path, Bytes> sources;
    for (const auto& entry : fs::directory_iterator(path))
        if (entry.path().extension() == ".sst" || entry.path().extension() == ".trl") sources.emplace(entry.path(), Read(entry.path()));
    Require(!sources.empty(), "native retirement fixture has no physical sources");
    Ok(db->Put({}, "wal-only", "acknowledged")); model["wal-only"] = "acknowledged"; Ok(db->SyncWAL());
    const auto wal = Peer::Wal(*db); const auto wal_before = Read(wal);
    Require(wal_before.size() > wal_frame::kPage, "native retirement has no acknowledged WAL frame");
    Fault fault; fault.map = &Peer::Routes(*db); fault.invocation = &Peer::Context(*db); fault.directory = path.string();
    {
        Observe observe(fault);
        struct CallbackDrain {
            DB& db; Fault& fault;
            ~CallbackDrain() { fault.Release(); db.BeginShutdown(); (void)db.Close(); }
        } callback_drain{*db, fault};
        Peer::Pause(*db, false);
        background_fixture::Wait([&] { return Peer::Context(*db).error() == EILSEQ && Peer::Notified(*db); },
                                "actual native source-domain mismatch did not notify its owner");
        Require(fault.refused == 1, "native fixture did not reach its exact source-domain proof");
        Corruption(db->Resume()); Corruption(db->Put({}, "refused", "never"));
        Ok(independent->Put({}, "independent", "healthy")); Ok(independent->SyncWAL());
        Corruption(db->Close()); Require(Peer::Joined(*db) && !fault.repeated_failure,
                                       "terminal native retirement retained callbacks or resubmitted failed domain");
        const auto memory = Peer::Memory(*db);
        Require(memory.scratch_reserved_live_bytes == 0 && memory.map_transient_reserved_live_bytes == 0 &&
                    memory.map_debt_reserved_live_bytes > 0, "failed source debt was released before terminal routing retirement");
        for (const auto& [file, bytes] : sources) Require(Read(file) == bytes, "failed source-domain proof retired physical source authority");
        Require(std::any_of(fault.durable_files.begin(), fault.durable_files.end(), [&](const auto& file) {
            return file.first.extension() == ".sst" && sources.find(file.first) == sources.end();
        }), "native retirement did not retain a readable output image");
        for (const auto& [file, bytes] : fault.durable_files) Require(Read(file) == bytes, "failed source proof changed committed output/source authority");
        const auto wal_after = Read(wal);
        Require(wal_after.size() >= wal_before.size() && std::equal(wal_before.begin(), wal_before.end(), wal_after.begin()),
                "failed source-domain proof discarded acknowledged WAL prefix");
        Require(Peer::FinalRetirement(*db), "terminal map retirement retained route/workspace debt");
    }
    drain.active = false; db.reset();
    for (const auto& [file, bytes] : fault.durable_files) Require(Read(file) == bytes, "terminal map release retired committed recovery authority");
    Ok(DB::Open(background_fixture::Options(), path.string(), &db)); Check(*db, model); Ok(db->Close()); Ok(independent->Close());
}
void AbortPolicy(const char* executable) {
    int pipefd[2]; Require(::pipe(pipefd) == 0, "cannot capture opt-in invariant diagnostic");
    const pid_t child = ::fork();
    if (child < 0) { ::close(pipefd[0]); ::close(pipefd[1]); throw std::runtime_error("cannot start opt-in invariant child"); }
    if (child == 0) {
        ::close(pipefd[0]);
        if (::dup2(pipefd[1], STDERR_FILENO) < 0) _exit(126);
        ::close(pipefd[1]); ::execl(executable, executable, "--abort", static_cast<char*>(nullptr)); _exit(127);
    }
    ::close(pipefd[1]); std::string diagnostic; char buffer[4096];
    for (;;) {
        const auto count = ::read(pipefd[0], buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        Require(count >= 0, "cannot read opt-in invariant diagnostic");
        if (!count) break;
        diagnostic.append(buffer, static_cast<size_t>(count));
    }
    ::close(pipefd[0]); std::cerr << diagnostic; // preserve child sanitizer evidence
    int status = 0;
    while (::waitpid(child, &status, 0) < 0) Require(errno == EINTR, "cannot join opt-in invariant child");
    Require(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT &&
                diagnostic.find("[trl-source-domain-population] invariant violation") != std::string::npos,
            "opt-in source invariant did not abort at its intended proof boundary");
}
}
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--abort") {
        const rlimit limit{0, 0}; (void)::setrlimit(RLIMIT_CORE, &limit);
        Direct(false, false, true); return 2;
    }
    char pattern[] = "/tmp/axiom-source-retirement-XXXXXX";
    const char* directory = ::mkdtemp(pattern); if (!directory) return 2;
    try {
        Require(argc <= 2, "unexpected source-retirement arguments");
        const std::string mode = argc == 2 ? argv[1] : "all";
        Require(mode == "all" || mode == "--direct" || mode == "--native", "unknown source-retirement mode");
        if (mode == "all" || mode == "--direct") {
            Direct(false); Direct(false, true); Direct(true);
            AbortPolicy(fs::read_symlink("/proc/self/exe").c_str());
        }
        if (mode == "all" || mode == "--native") {
            Native(fs::path(directory) / "native");
        }
        fs::remove_all(directory);
        std::cout << "PASS source retirement invariant preserves epoch, debt and recovery mode=" << mode << '\n'; return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << directory << '\n'; return 1;
    }
}
