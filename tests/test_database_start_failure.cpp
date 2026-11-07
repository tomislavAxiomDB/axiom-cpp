#include "axiom/db.h"
#include "async_page_writer.h"
#include "background_error_fixture.h"
#include "database.h"
#include "db_options.h"
#include "wal_frame.h"

#include <atomic>
#include <array>
#include <cerrno>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <pthread.h>
#include <sys/mman.h>
#include <set>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

namespace axiom {
struct ShutdownTestPeer {
    static std::string CurrentWal(DB& db) {
        auto& native = *db.NativeForTesting();
        std::lock_guard<std::mutex> lock(native.wal_mutex_);
        return native.current_wal_file_path_;
    }
};
}
namespace {
using namespace axiom;
namespace fs = std::filesystem;
void Require(bool value, const std::string& reason) { if (!value) throw std::runtime_error(reason); }
void Ok(const Status& status) { Require(status.ok(), status.ToString()); }
struct Failure {
    const pthread_t owner = ::pthread_self();
    const unsigned target;
    const std::string replay_wal;
    std::atomic<bool> armed{false}, fired{false};
    std::mutex mutex;
    unsigned attempts = 0, created = 0, joined = 0;
    std::set<pthread_t> live;
    explicit Failure(unsigned ordinal, std::string wal) : target(ordinal), replay_wal(std::move(wal)) {}
};
std::atomic<Failure*> failure{nullptr};
struct ObserveFailure {
    explicit ObserveFailure(Failure& value) { failure.store(&value, std::memory_order_release); }
    ~ObserveFailure() { failure.store(nullptr, std::memory_order_release); }
};
struct MappingFailure {
    std::array<void*, 2> mapped{};
    std::array<unsigned, 2> unmapped{};
    unsigned count = 0;
    bool refuse_next_allocation = false, refused = false, wrong_length = false;
};
MappingFailure* mapping_failure = nullptr; // single-threaded constructor fixture only
class Capture final : public Logger {
public:
    Capture() : Logger(LogLevel::Info) {}
    std::string Text() { std::lock_guard<std::mutex> lock(mutex_); return text_; }
private:
    Status Write(LogLevel, std::string_view, std::string_view text) override {
        if (auto* fault = failure.load(std::memory_order_acquire);
            fault && ::pthread_equal(fault->owner, ::pthread_self()) &&
            text.find("[compaction-executor]") != std::string_view::npos)
            fault->armed.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lock(mutex_); text_.append(text); return {};
    }
    std::mutex mutex_;
    std::string text_;
};
std::string Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    Require(bool(input), "cannot read " + path.string());
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
std::map<fs::path, std::string> Sources(const fs::path& directory) {
    std::map<fs::path, std::string> sources;
    for (const auto& file : fs::directory_iterator(directory))
        if (file.is_regular_file() && (file.path().extension() == ".sst" ||
                                      file.path().extension() == ".marker"))
            sources.emplace(file.path().filename(), Read(file.path()));
    return sources;
}
void Model(DB& db) {
    for (const auto& [key, expected] : std::map<std::string, std::string>{
             {"disk", "committed"}, {"wal-first", "one"}, {"wal-second", "two"}}) {
        std::vector<uint8_t> value; Ok(db.Get({}, key, &value));
        Require(std::string(value.begin(), value.end()) == expected, "recovered model mismatch");
    }
}
void Seed(const fs::path& root) {
    fs::create_directories(root);
    std::unique_ptr<DB> db;
    Ok(DB::Open(background_fixture::Options(), (root / "db").string(), &db));
    Ok(db->Put({}, "disk", "committed")); Ok(db->SyncWAL());
    Ok(db->Put({}, "wal-first", "one")); Ok(db->SyncWAL());
    Ok(db->Put({}, "wal-second", "two")); Ok(db->SyncWAL());
    std::ofstream metadata(root / "required-wal.txt");
    metadata << fs::path(ShutdownTestPeer::CurrentWal(*db)).filename().string();
    metadata.close(); Require(bool(metadata), "cannot save required WAL identity");
    // A real crash leaves acknowledged, unflushed frames and no disk cohort
    // that optional maintenance could legitimately rewrite during startup.
    // Every later
    // fixture exec starts fresh; no process-global worker pool is inherited.
    _exit(86);
}
void Case(const fs::path& root, unsigned target) {
    const auto path = root / "db";
    const auto required = path / Read(root / "required-wal.txt");
    const auto wal_before = Read(required);
    Require(wal_before.size() > 2 * wal_frame::kPage, "seed lacks two acknowledged frame pages");
    const auto sources = Sources(path);
    Require(sources.empty(), "seed unexpectedly permits disk compaction before fault");
    auto logger = std::make_shared<Capture>();
    auto options = background_fixture::Options(); options.logger = logger;
    Failure fault(target, required.string());
    std::unique_ptr<DB> db;
    Status status;
    { ObserveFailure observe(fault); status = DB::Open(options, path.string(), &db); }
    const int error = target ? EAGAIN : EIO;
    Require(fault.armed.load() && fault.fired.load(), "startup fault did not reach intended boundary");
    Require(!db && status.code() == Status::FromError(std::error_code(error, std::system_category())).code() &&
            status.message().find(std::error_code(error, std::system_category()).message()) != std::string::npos,
            "failed Open lost original errno: " + status.ToString());
    {
        std::lock_guard<std::mutex> lock(fault.mutex);
        Require(fault.created > 0 && fault.created == fault.joined && fault.live.empty(),
                "failed Open left an actually started native thread unjoined");
    }
    const auto diagnostics = logger->Text();
    std::cout << diagnostics;
    Require(diagnostics.find("[startup-cleanup] joined=1 reserved=0 workspace=0 cache=0") != std::string::npos,
            "failed Open retained charged memory after real joins");
    Require(Read(required) == wal_before, "failed Open changed required acknowledged WAL bytes");
    Require(Sources(path) == sources, "prepublication failure changed committed source authority");
    // Neither the failed Open nor its cleanup changes the other DB's policy
    // or ability to publish and recover a new durable mutation.
    std::unique_ptr<DB> other;
    Ok(DB::Open(options, (root / "independent").string(), &other));
    Ok(other->Put({}, "independent", "alive")); Ok(other->SyncWAL()); Ok(other->Flush()); Ok(other->Close());
    Ok(DB::Open(options, path.string(), &db)); Model(*db); Ok(db->Close()); db.reset();
    Ok(DB::Open(options, path.string(), &db)); Model(*db); Ok(db->Close());
    std::cout << "PASS failed-start target=" << target << " created=" << fault.created
              << " joined=" << fault.joined << " original-errno=" << error << '\n';
}
void PagePool() {
    Failure fault(2, {});
    fault.armed.store(true, std::memory_order_release);
    std::error_code reported;
    {
        ObserveFailure observe(fault);
        try { (void)PageWritePool::Instance(); }
        catch (const std::system_error& error) { reported = error.code(); }
    }
    Require(reported.value() == EAGAIN && fault.fired.load() &&
            fault.created == 1 && fault.joined == 1 && fault.live.empty(),
            "partial page-pool constructor did not join before reporting EAGAIN");
    // No request could have entered the not-yet-constructed singleton. C++
    // retries initialization normally after the original exception escapes.
    Require(PageWritePool::Instance().thread_count() > 0, "page-pool construction could not retry");
    std::cout << "PASS partial page-pool construction joined before retry\n";
}
void MappingOwner() {
    MappingFailure fault;
    bool refused = false;
    {
        mapping_failure = &fault;
        struct Reset { ~Reset() { mapping_failure = nullptr; } } reset;
        try { AsyncPageWriter writer(wal_frame::kPage, 2); }
        catch (const std::bad_alloc&) { refused = true; }
    }
    Require(refused && fault.refused && fault.count == 2 && !fault.wrong_length &&
            fault.unmapped[0] == 1 && fault.unmapped[1] == 1,
            "failed buffer ownership insertion leaked or double-unmapped a buffer");
    { AsyncPageWriter writer(wal_frame::kPage, 2); }
    std::cout << "PASS buffer ownership allocation refusal releases exact mappings\n";
}
void Execute(const std::vector<std::string>& arguments, int expected) {
    const std::string executable = fs::read_symlink("/proc/self/exe").string();
    std::vector<char*> argv{const_cast<char*>(executable.c_str())};
    for (const auto& argument : arguments) argv.push_back(const_cast<char*>(argument.c_str()));
    argv.push_back(nullptr);
    const pid_t child = ::fork(); Require(child >= 0, "fork failed");
    if (child == 0) { ::execv(executable.c_str(), argv.data()); _exit(94); }
    int status;
    while (::waitpid(child, &status, 0) < 0) Require(errno == EINTR, "waitpid failed");
    // stdout/stderr are inherited and retained in the complete CTest log,
    // including sanitizer diagnostics from intentional crash children.
    Require(WIFEXITED(status) && WEXITSTATUS(status) == expected,
            "failed-start child exit/signal mismatch");
}
}

// std::thread's pthread calls live in libstdc++; executable symbol interposition
// reaches those real calls, unlike --wrap on only this target's static objects.
extern "C" int pthread_create(pthread_t* thread, const pthread_attr_t* attributes,
                                void* (*entry)(void*), void* argument) noexcept {
    using Create = int (*)(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
    static const auto real = reinterpret_cast<Create>(::dlsym(RTLD_NEXT, "pthread_create"));
    if (!real) return EAGAIN;
    auto* fault = failure.load(std::memory_order_acquire);
    const bool observe = fault && fault->armed.load(std::memory_order_acquire) &&
                         ::pthread_equal(fault->owner, ::pthread_self());
    if (observe) {
        std::lock_guard<std::mutex> lock(fault->mutex);
        if (++fault->attempts == fault->target) {
            fault->fired.store(true, std::memory_order_release); return EAGAIN;
        }
    }
    const int result = real(thread, attributes, entry, argument);
    if (observe && result == 0) {
        std::lock_guard<std::mutex> lock(fault->mutex);
        fault->live.insert(*thread); ++fault->created;
    }
    return result;
}
extern "C" int pthread_join(pthread_t thread, void** result) {
    using Join = int (*)(pthread_t, void**);
    static const auto real = reinterpret_cast<Join>(::dlsym(RTLD_NEXT, "pthread_join"));
    if (!real) return ESRCH;
    const int status = real(thread, result);
    if (auto* fault = failure.load(std::memory_order_acquire); fault && status == 0) {
        std::lock_guard<std::mutex> lock(fault->mutex);
        if (fault->live.erase(thread)) ++fault->joined;
    }
    return status;
}
extern "C" void* __real_mmap(void*, size_t, int, int, int, off_t);
extern "C" void* __wrap_mmap(void* address, size_t size, int protection, int flags, int fd, off_t offset) {
    void* result = __real_mmap(address, size, protection, flags, fd, offset);
    if (mapping_failure && result != MAP_FAILED && size == wal_frame::kPage &&
        (flags & MAP_ANONYMOUS) && mapping_failure->count < mapping_failure->mapped.size()) {
        auto& fault = *mapping_failure;
        fault.mapped[fault.count++] = result;
        if (fault.count == fault.mapped.size()) fault.refuse_next_allocation = true;
    }
    return result;
}
extern "C" int __real_munmap(void*, size_t);
extern "C" int __wrap_munmap(void* address, size_t size) {
    if (mapping_failure) {
        for (size_t i = 0; i < mapping_failure->count; ++i)
            if (mapping_failure->mapped[i] == address) {
                ++mapping_failure->unmapped[i];
                mapping_failure->wrong_length |= size != wal_frame::kPage;
            }
    }
    return __real_munmap(address, size);
}
extern "C" void* __real__Znwm(size_t);
extern "C" void* __wrap__Znwm(size_t size) {
    if (mapping_failure && mapping_failure->refuse_next_allocation) {
        mapping_failure->refuse_next_allocation = false;
        mapping_failure->refused = true;
        throw std::bad_alloc();
    }
    return __real__Znwm(size);
}
extern "C" ssize_t __real_pread(int, void*, size_t, off_t);
extern "C" ssize_t __wrap_pread(int fd, void* buffer, size_t bytes, off_t offset) {
    if (auto* fault = failure.load(std::memory_order_acquire);
        fault && fault->target == 0 && fault->armed.load(std::memory_order_acquire) &&
        offset >= static_cast<off_t>(2 * wal_frame::kPage)) {
        char link[64], path[4096]; std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
        const auto length = ::readlink(link, path, sizeof(path));
        if (length > 0 && static_cast<size_t>(length) < sizeof(path)) {
            path[length] = '\0';
            if (fault->replay_wal == path) {
                // The first frame has already been validated and applied.
                // Refuse only ReplayWal's later read, after startup validation
                // and every native thread have completed successfully.
                fault->fired.store(true, std::memory_order_release);
                errno = EIO; return -1;
            }
        }
    }
    return __real_pread(fd, buffer, bytes, offset);
}
int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string(argv[1]) == "--page-pool") { PagePool(); return 0; }
        if (argc == 2 && std::string(argv[1]) == "--mapping-owner") { MappingOwner(); return 0; }
        if (argc == 3 && std::string(argv[1]) == "--seed") { Seed(argv[2]); return 95; }
        if (argc == 4 && std::string(argv[1]) == "--case") {
            Case(argv[2], static_cast<unsigned>(std::stoul(argv[3]))); return 0;
        }
        char pattern[] = "/tmp/axiom-start-failure-XXXXXX";
        const char* made = ::mkdtemp(pattern); Require(made, "mkdtemp failed");
        const fs::path root(made), seed = root / "seed";
        Execute({"--page-pool"}, 0);
        Execute({"--mapping-owner"}, 0);
        Execute({"--seed", seed.string()}, 86);
        DatabaseConfig config;
        Ok(BuildPublicDatabaseConfig(background_fixture::Options(), "unused-fixture-path", &config));
        // Ordinals begin immediately after the existing executor diagnostic:
        // governor, WAL sync/retire/drain, trim, flush, compaction, preparer,
        // cache, smoothing. Derive every configurable span, never retune it.
        unsigned next = 1 + (config.disable_wal ? 0 : 3) + (config.malloc_trim_interval_ms ? 1 : 0);
        std::set<unsigned> targets{2, 3, 4};
        next += static_cast<unsigned>(std::min<size_t>(config.num_flush_threads, config.k_l0));
        targets.insert(next);
        next += static_cast<unsigned>(config.num_compaction_threads); targets.insert(next);
        if (config.memtable_pipeline_budget_bytes) targets.insert(++next);
        if (config.page_cache_share_pipeline) targets.insert(++next);
        targets.insert(++next); targets.insert(0); // actual partially applied replay
        for (const auto target : targets) {
            const auto path = root / ("case-" + std::to_string(target));
            fs::copy(seed, path, fs::copy_options::recursive);
            Execute({"--case", path.string(), std::to_string(target)}, 0);
        }
        fs::remove_all(root);
        std::cout << "PASS partial native thread startup, original errors, joined replay cleanup and reopen\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n'; return 1;
    }
}
