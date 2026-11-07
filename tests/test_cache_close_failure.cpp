#include "database.h"
#include "background_error_fixture.h"
#include "shared_page_cache.h"
#include "wal_frame.h"

#include <array>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <sys/wait.h>
#include <unistd.h>

namespace axiom {
struct SharedPipelineCacheTestPeer {
    static const std::string& Path(Database& db) { return db.config_.data_directory; }
    static pthread_t Sampler(Database& db) { return db.page_cache_thread_.native_handle(); }
    static bool SamplerJoinable(Database& db) { return db.page_cache_thread_.joinable(); }
    static MemtableBudgetController* Budget(Database& db) { return db.memtable_budget_.get(); }
    static IoRetryContext& Owner(Database& db) { return db.shutdown_io_; }
    static void FillLoan(Database& db) {
        // Identical deterministic lending operation used by
        // test_shared_pipeline_cache, after the actual sampler has joined.
        background_fixture::Wait([&] {
            return db.memtable_budget_->GetSnapshot().pending_memtables == 0;
        }, "pending preparation did not leave cache lending boundary");
        db.page_cache_->SetElasticTarget(db.config_.memtable_pipeline_budget_bytes, 0);
        const size_t slabs = db.page_cache_->GetStats().elastic_bytes / ElasticPageCache::kSlabBytes;
        for (size_t shard = 0; shard < std::min(slabs, ElasticPageCache::kShards); ++shard) {
            PageCache::Key key{99, 7, 0};
            while (PageCache::KeyHash{}(key) % ElasticPageCache::kShards != shard) ++key.page;
            std::array<uint8_t, 4096> page{}; page.fill(static_cast<uint8_t>(shard + 1));
            db.page_cache_->Insert(key, page.data());
        }
    }
    static bool Joined(Database& db) {
        if (!db.shutdown_complete_.load() || db.in_flight_flushes_.load() ||
            db.in_flight_compactions_.load() || db.active_compaction_work_.load() ||
            db.shutdown_io_.retrying_requests()) return false;
        for (const auto& t : db.flush_threads_) if (t.joinable()) return false;
        for (const auto& t : db.compaction_threads_) if (t.joinable()) return false;
        return !db.page_cache_thread_.joinable() && !db.memtable_prepare_thread_.joinable() &&
            !db.smoothing_sample_thread_.joinable() && !db.wal_drain_thread_.joinable() &&
            !db.wal_sync_thread_.joinable() && !db.wal_retire_thread_.joinable();
    }
    static std::string Wal(Database& db) {
        std::lock_guard<std::mutex> lock(db.wal_mutex_); return db.current_wal_file_path_;
    }
};
struct SharedPageCacheTestPeer {
    static size_t Valid(void* slab) {
        const auto& metadata = *static_cast<ElasticPageCache::Metadata*>(slab);
        size_t result = 0; for (const auto& slot : metadata.slots) result += slot.valid != 0;
        return result;
    }
};
}
namespace {
using namespace axiom;
using Peer = SharedPipelineCacheTestPeer;
namespace fs = std::filesystem;
void Check(bool condition, const char* text) { if (!condition) throw std::runtime_error(text); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
std::string Read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary); Check(bool(in), "read evidence failed");
    return {std::istreambuf_iterator<char>(in), {}};
}
// Exact WAL-on profile of test_shared_pipeline_cache, including its original
// explicit environment in main. These are correctness settings, not a tuning.
DatabaseConfig Config(const fs::path& path) {
    DatabaseConfig c;
    c.data_directory = path.string(); c.disable_wal = false;
    c.num_memtables = 4; c.adaptive_memtable_shards = false;
    c.max_memtable_size = 2u << 20;
    c.memtable_pipeline_budget_bytes = 64u << 20;
    c.resident_pipeline_budget_bytes = 96u << 20;
    c.memtable_expected_entry_bytes = 160;
    c.max_immutable_memtable_sets = 7;
    c.num_flush_threads = 2; c.num_flush_sort_threads = 2;
    c.num_compaction_threads = 1; c.merge_partitions = 2;
    c.size_tiered = true; c.k_l0 = 4;
    c.trlmap_bit_space_power = 18; c.trlmap_lookahead_bits = 16;
    c.trlmap_governor_fpr = 0.05;
    c.delayed_write_bytes_per_sec = 0; c.malloc_trim_interval_ms = 0;
    c.page_cache_bytes = 65536; c.page_cache_share_pipeline = true;
    return c;
}
std::array<uint8_t, 8> Key(uint64_t n) {
    std::array<uint8_t, 8> key{};
    for (int i = 7; i >= 0; --i) { key[i] = n & 255; n >>= 8; }
    return key;
}
void Put(Database& db, unsigned n) {
    const auto key = Key(n); const std::string value = "acknowledged-" + std::to_string(n);
    WriteOptions options; options.sync = true;
    Ok(db.Put(options, Slice(key.data(), key.size()), value));
}
void Model(Database& db, unsigned count) {
    for (unsigned n = 0; n < count; ++n) {
        const auto key = Key(n); std::vector<uint8_t> value; std::error_code error;
        Check(db.Get(key.data(), key.size(), value, error) && !error &&
            std::string(value.begin(), value.end()) == "acknowledged-" + std::to_string(n),
            "reopen lost acknowledged model");
    }
}
template<class F> int Failure(F&& f) {
    try { f(); return 0; } catch (const std::system_error& error) { return error.code().value(); }
}
struct Fault {
    explicit Fault(fs::path path) : directory(path.string()), creator(pthread_self()) {}
    std::string directory, replay_wal;
    pthread_t creator;
    bool startup = false;
    std::atomic<bool> replay_armed{false}, replay_refused{false};
    std::atomic<bool> hold_write{false}, write_entered{false}, release_write{false};
    std::atomic<bool> bad_buffer{false}, setup_error{false}, unmap_error{false}, early_charge{false};
    std::atomic<unsigned> reclaim_refusals{0}, stop_calls{0}, mapped{0}, unmapped{0};
    std::array<void*, ElasticPageCache::kShards> mappings{};
    std::array<size_t, ElasticPageCache::kShards> lengths{};
    std::array<unsigned, ElasticPageCache::kShards> releases{};
    MemtableBudgetController* budget = nullptr; // member outlives cache destruction
    std::atomic<size_t> retained{0};
    std::atomic<int> stop_result{0}, terminal{0};
    void* failed_slab = nullptr;
    std::mutex mutex;
    std::array<pthread_t, 128> threads{};
    std::array<bool, 128> joined{};
    size_t created = 0, join_count = 0;
    bool Matches(int fd, bool wal = false) const noexcept {
        char link[64], path[4096]; std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
        const auto length = ::readlink(link, path, sizeof(path));
        if (length <= 0 || static_cast<size_t>(length) >= sizeof(path)) return false;
        if (wal) return static_cast<size_t>(length) == replay_wal.size() &&
            !std::memcmp(path, replay_wal.data(), replay_wal.size());
        return static_cast<size_t>(length) > directory.size() + 4 &&
            !std::memcmp(path, directory.data(), directory.size()) && path[directory.size()] == '/' &&
            !std::memcmp(path + length - 4, ".sst", 4);
    }
};
std::atomic<Fault*> active{nullptr};
struct Observe {
    explicit Observe(Fault& f) { Check(active.exchange(&f) == nullptr, "overlapping fixture"); }
    ~Observe() { active = nullptr; }
};
struct StopCall { Fault* fault; Database* db; pthread_t sampler; bool seeded = false; };
thread_local StopCall* stopping = nullptr;
class Capture final : public Logger {
public:
    Capture() : Logger(LogLevel::Info) {}
    std::string Text() { std::lock_guard<std::mutex> lock(mutex_); return text_; }
private:
    Status Write(LogLevel, std::string_view, std::string_view text) override {
        auto* f = active.load();
        if (f && f->startup && pthread_equal(f->creator, pthread_self()) &&
            text.find("[compaction-executor]") != std::string_view::npos) f->replay_armed = true;
        std::lock_guard<std::mutex> lock(mutex_); text_.append(text); return {};
    }
    std::mutex mutex_; std::string text_;
};
uint64_t Hash(const void* data, size_t bytes) {
    uint64_t hash = 1469598103934665603ULL;
    for (size_t i = 0; i < bytes; ++i) hash = (hash ^ static_cast<const uint8_t*>(data)[i]) * 1099511628211ULL;
    return hash;
}
bool HoldWrite(int fd, const void* data, size_t bytes) {
    auto* f = active.load();
    if (!f || !f->hold_write.load() || !f->Matches(fd)) return false;
    const auto before = Hash(data, bytes);
    f->write_entered.store(true, std::memory_order_release);
    while (!f->release_write.load(std::memory_order_acquire)) std::this_thread::yield();
    if (Hash(data, bytes) != before) f->bad_buffer = true;
    errno = EIO; return true;
}
}

extern "C" std::error_code RealStop(axiom::Database*)
    asm("__real__ZN5axiom8Database19StopPageCacheThreadEv");
extern "C" std::error_code WrapStop(axiom::Database*)
    asm("__wrap__ZN5axiom8Database19StopPageCacheThreadEv");
extern "C" std::error_code WrapStop(axiom::Database* db) {
    auto* f = active.load();
    if (!f || f->directory != Peer::Path(*db) || !Peer::SamplerJoinable(*db)) return RealStop(db);
    StopCall call{f, db, Peer::Sampler(*db)};
    auto* prior = stopping; stopping = &call;
    struct Restore { StopCall* prior; ~Restore() { stopping = prior; } } restore{prior};
    ++f->stop_calls; f->budget = Peer::Budget(*db);
    const auto result = RealStop(db);
    f->stop_result = result.value(); f->terminal = Peer::Owner(*db).error();
    Check(call.seeded && !f->setup_error && f->failed_slab &&
          SharedPageCacheTestPeer::Valid(f->failed_slab) == 0,
          "cache close did not exercise populated partial-discard invalidation");
    Check(f->budget->GetSnapshot().cache_reserved_bytes == f->retained.load(),
          "failed discard returned a live cache loan");
    return result;
}
// std::thread calls pthread inside libstdc++; direct executable interposition
// is needed for exact successful-join observation, as in the startup fixture.
extern "C" int pthread_create(pthread_t* thread, const pthread_attr_t* attributes,
                              void* (*entry)(void*), void* argument) noexcept {
    using Create = int (*)(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
    static auto real = reinterpret_cast<Create>(dlsym(RTLD_NEXT, "pthread_create"));
    if (!real) return EAGAIN;
    const int result = real(thread, attributes, entry, argument);
    auto* f = active.load();
    if (result == 0 && f && pthread_equal(f->creator, pthread_self())) {
        std::lock_guard<std::mutex> lock(f->mutex);
        if (f->created == f->threads.size()) f->setup_error = true;
        else f->threads[f->created++] = *thread;
    }
    return result;
}
extern "C" int pthread_join(pthread_t thread, void** result) {
    using Join = int (*)(pthread_t, void**);
    static auto real = reinterpret_cast<Join>(dlsym(RTLD_NEXT, "pthread_join"));
    if (!real) return ESRCH;
    const int status = real(thread, result);
    auto* f = active.load();
    if (status == 0 && f) {
        std::lock_guard<std::mutex> lock(f->mutex);
        for (size_t i = 0; i < f->created; ++i) if (!f->joined[i] && pthread_equal(thread, f->threads[i])) {
            f->joined[i] = true; ++f->join_count; break;
        }
    }
    if (status == 0 && stopping && !stopping->seeded && pthread_equal(thread, stopping->sampler)) {
        stopping->seeded = true;
        try {
            Peer::FillLoan(*stopping->db);
            const size_t bytes = stopping->fault->budget->GetSnapshot().cache_reserved_bytes;
            stopping->fault->retained = bytes;
            if (bytes == 0) stopping->fault->setup_error = true;
        } catch (...) { stopping->fault->setup_error = true; }
    }
    return status;
}
extern "C" int __real_madvise(void*, size_t, int);
extern "C" int __wrap_madvise(void* address, size_t bytes, int advice) {
    auto* f = active.load();
    if (f && advice == MADV_NOHUGEPAGE && pthread_equal(f->creator, pthread_self())) {
        const unsigned index = f->mapped.fetch_add(1);
        if (index >= f->mappings.size()) f->setup_error = true;
        else { f->mappings[index] = address; f->lengths[index] = bytes; }
    }
    if (stopping && advice == MADV_DONTNEED && !stopping->fault->reclaim_refusals.exchange(1)) {
        auto& current = *stopping->fault;
        current.failed_slab = address;
        if (bytes != ElasticPageCache::kSlabBytes || SharedPageCacheTestPeer::Valid(address) == 0)
            current.setup_error = true;
        // The existing cache test's worst-case partial discard: payload pages
        // disappear while old key metadata survives until production cleanup.
        if (__real_madvise(static_cast<uint8_t*>(address) + ElasticPageCache::kMetadataBytes,
                bytes - ElasticPageCache::kMetadataBytes, advice) != 0) current.setup_error = true;
        errno = ENOSPC; return -1;
    }
    return __real_madvise(address, bytes, advice);
}
extern "C" int __real_munmap(void*, size_t);
extern "C" int __wrap_munmap(void* address, size_t bytes) {
    auto* f = active.load();
    if (f) for (size_t i = 0; i < std::min<size_t>(f->mapped.load(), f->mappings.size()); ++i) {
        if (address != f->mappings[i]) continue;
        if (f->retained && (!f->budget || f->budget->GetSnapshot().cache_reserved_bytes < f->retained.load()))
            f->early_charge = true;
        if (bytes != f->lengths[i] || ++f->releases[i] != 1) f->unmap_error = true;
        const int result = __real_munmap(address, bytes);
        if (result) f->unmap_error = true;
        ++f->unmapped;
        return result;
    }
    return __real_munmap(address, bytes);
}
extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" ssize_t __real_pwrite(int, const void*, size_t, off_t);
extern "C" ssize_t __real_pread(int, void*, size_t, off_t);
extern "C" ssize_t __wrap_write(int fd, const void* data, size_t bytes) {
    if (HoldWrite(fd, data, bytes)) return -1;
    return __real_write(fd, data, bytes);
}
extern "C" ssize_t __wrap_pwrite(int fd, const void* data, size_t bytes, off_t offset) {
    if (HoldWrite(fd, data, bytes)) return -1;
    return __real_pwrite(fd, data, bytes, offset);
}
extern "C" ssize_t __wrap_pread(int fd, void* data, size_t bytes, off_t offset) {
    auto* f = active.load();
    if (f && f->startup && f->replay_armed && offset >= static_cast<off_t>(2 * wal_frame::kPage) && f->Matches(fd, true)) {
        f->replay_refused = true; errno = EIO; return -1;
    }
    return __real_pread(fd, data, bytes, offset);
}

namespace {
void Released(const Fault& f) {
    Check(!f.setup_error && !f.bad_buffer && !f.unmap_error && !f.early_charge &&
        f.mapped == ElasticPageCache::kShards && f.unmapped == f.mapped &&
        f.stop_calls == 1 && f.reclaim_refusals == 1 && f.retained != 0 && f.stop_result == ENOSPC,
        "cache mapping/loan/error lifetime evidence missing");
}
void CloseCase(const fs::path& path, bool destructor) {
    Fault fault(path); Observe observe(fault);
    auto config = Config(path); config.abort_on_invariant_violation = destructor;
    auto db = std::make_unique<Database>(config);
    for (unsigned i = 0; i < 32; ++i) Put(*db, i);
    const auto wal = Peer::Wal(*db), wal_before = Read(wal);
    Check(wal_before.size() > wal_frame::kPage, "fixture lacks acknowledged WAL");
    if (destructor) {
        // No external API call may overlap object destruction. This arm uses
        // destructor-first Shutdown with its ordinary native workers alive;
        // the separate explicit arm below holds a real accepted I/O borrower.
        db.reset();
        std::lock_guard<std::mutex> lock(fault.mutex);
        Check(fault.created > 0 && fault.created == fault.join_count,
              "destructor-first Close left actual native workers unjoined");
    } else {
        fault.hold_write = true;
        auto flushing = std::async(std::launch::async, [&] { return Failure([&] { db->ForceFlush(); }); });
        std::future<int> closing;
        struct Drain {
            Fault& fault; std::unique_ptr<Database>& db; std::future<int>& flushing; std::future<int>& closing;
            ~Drain() {
                fault.release_write = true;
                if (flushing.valid()) flushing.wait();
                if (closing.valid()) closing.wait();
                if (db) { db->BeginShutdown(); try { db->Shutdown(); } catch (...) {} }
            }
        } drain{fault, db, flushing, closing};
        background_fixture::Wait([&] { return fault.write_entered.load(); }, "accepted flush write was not held");
        closing = std::async(std::launch::async, [&] { return Failure([&] { db->Shutdown(); }); });
        background_fixture::Wait([&] { return Peer::Owner(*db).error() == ENOSPC; }, "cache refusal did not latch owner");
        Check(closing.wait_for(std::chrono::milliseconds(20)) != std::future_status::ready,
              "Close returned while an actual accepted buffer remained borrowed");
        fault.release_write = true;
        Check(flushing.wait_for(std::chrono::seconds(15)) == std::future_status::ready, "flush did not drain");
        Check(flushing.get() == ENOSPC, "accepted flush changed initiating error");
        Check(closing.wait_for(std::chrono::seconds(15)) == std::future_status::ready, "Close did not join");
        Check(closing.get() == ENOSPC, "Close changed reclaim failure");
        Check(Peer::Joined(*db) && Failure([&] { db->Shutdown(); }) == ENOSPC,
              "failed Close did not memoize joined terminal state");
        Check(db->GetMemtablePipelineStats().current_reserved_bytes == 0 &&
              db->GetMemtablePipelineStats().cache_reserved_bytes == fault.retained.load(),
              "Close released retained physical cache charge or kept memtable owner");
        const auto expected = Status::FromError({ENOSPC, std::system_category()});
        const auto refused = Key(32);
        Check(db->Resume().ToString() == expected.ToString() &&
              db->Put({}, Slice(refused.data(), refused.size()), "rejected").ToString() == expected.ToString(),
              "Resume or write cleared cache-close failure");
        db.reset();
    }
    Released(fault);
    const auto wal_after = Read(wal);
    Check(wal_after.size() >= wal_before.size() && wal_after.compare(0, wal_before.size(), wal_before) == 0,
          "failed close discarded acknowledged WAL prefix");
    active = nullptr;
    Database reopened(Config(path)); Model(reopened, 32);
    const auto refused = Key(32); std::vector<uint8_t> absent; std::error_code error;
    Check(!reopened.Get(refused.data(), refused.size(), absent, error) && !error,
          "refused write appeared on reopen");
    reopened.Shutdown();
    Database other(Config(path.string() + "-independent")); Put(other, 0); Model(other, 1); other.Shutdown();
    std::cout << "PASS cache close partial discard, retained loan, accepted buffer drain and reopen destructor=" << destructor << '\n';
}
void Seed(const fs::path& path) {
    fs::create_directories(path);
    Database db(Config(path / "db")); Put(db, 0); Put(db, 1);
    std::ofstream out(path / "wal-name"); out << fs::path(Peer::Wal(db)).filename().string(); out.close();
    Check(bool(out), "seed WAL identity write failed");
    _exit(86); // intentional acknowledged-WAL crash; re-open runs via exec
}
void Startup(const fs::path& root) {
    const auto path = root / "db", wal = path / Read(root / "wal-name");
    const auto before = Read(wal); Check(before.size() > 2 * wal_frame::kPage, "two replay frames required");
    Fault fault(path); fault.startup = true; fault.replay_wal = wal.string(); Observe observe(fault);
    auto config = Config(path); auto logger = std::make_shared<Capture>(); config.logger = logger;
    const int original = Failure([&] { Database db(config); });
    Check(original == EIO && fault.replay_refused && fault.terminal == EIO,
          "secondary cache refusal replaced original constructor error");
    {
        std::lock_guard<std::mutex> lock(fault.mutex);
        Check(fault.created > 0 && fault.created == fault.join_count, "failed construction left native threads unjoined");
    }
    Released(fault); Check(Read(wal) == before, "failed construction changed original WAL");
    const auto log = logger->Text(); std::cout << log;
    Check(log.find("[startup-cleanup] joined=1 reserved=0 workspace=0") != std::string::npos &&
          log.find("cache reclaim errno=") != std::string::npos,
          "constructor cleanup boundary not reached");
    active = nullptr;
    Database recovered(Config(path)); Model(recovered, 2); recovered.Shutdown();
    std::cout << "PASS original replay error survives secondary cache refusal and actual constructor joins\n";
}
void Execute(const std::vector<std::string>& arguments, int expected) {
    const auto executable = fs::read_symlink("/proc/self/exe").string();
    std::vector<char*> argv{const_cast<char*>(executable.c_str())};
    for (const auto& argument : arguments) argv.push_back(const_cast<char*>(argument.c_str()));
    argv.push_back(nullptr);
    const pid_t child = fork(); Check(child >= 0, "fork failed");
    if (!child) { execv(executable.c_str(), argv.data()); _exit(95); }
    int status;
    while (waitpid(child, &status, 0) < 0) Check(errno == EINTR, "waitpid failed");
    Check(WIFEXITED(status) && WEXITSTATUS(status) == expected, "child failed or signaled");
}
}
int main(int argc, char** argv) {
    alarm(120);
    setenv("AXIOM_WAL_DIRECT", "0", 1); setenv("AXIOM_WAL_SFR", "0", 1);
    setenv("AXIOM_IO_SCHED_MODE", "off", 1);
    try {
        if (argc == 3 && std::string(argv[1]) == "--seed") { Seed(argv[2]); return 96; }
        if (argc == 3 && std::string(argv[1]) == "--startup") { Startup(argv[2]); return 0; }
        char temporary[] = "/tmp/axiom-cache-close-XXXXXX";
        const auto made = mkdtemp(temporary); Check(made, "mkdtemp failed"); const fs::path root(made);
        Execute({"--seed", (root / "startup").string()}, 86);
        Execute({"--startup", (root / "startup").string()}, 0);
        CloseCase(root / "explicit", false); CloseCase(root / "destructor", true);
        fs::remove_all(root);
        std::cout << "PASS cache close and failed-start error containment with physical reservation lifetime\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << '\n'; return 1; }
}
