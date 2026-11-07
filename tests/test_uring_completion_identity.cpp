#include "axiom/db.h"
#include "background_error_fixture.h"
#include "database.h"
#include "io_account.h"
#include "uring_read.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <future>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

namespace axiom {
struct UringReadTestPeer {
    static bool Available() { return UringRead::Tl().ok; }
    static uint64_t PreviousIdentity() { return UringRead::Tag(UringRead::Tl().batch_seq, 0); }
    static uint64_t NextIdentity(size_t index) {
        return UringRead::Tag(static_cast<uint32_t>(UringRead::Tl().batch_seq + 1), index);
    }
    static bool Drained() {
        auto& r = UringRead::Tl();
        return !r.ok || (!io_uring_sq_ready(&r.ring) && !io_uring_cq_ready(&r.ring));
    }
    static void Extra(uint64_t identity) {
        auto& r = UringRead::Tl();
        auto* sqe = io_uring_get_sqe(&r.ring);
        if (!sqe) throw std::runtime_error("no fixture NOP slot");
        io_uring_prep_nop(sqe); io_uring_sqe_set_data64(sqe, identity);
        if (io_uring_submit(&r.ring) != 1) throw std::runtime_error("NOP not accepted");
        io_uring_cqe* cqe = nullptr;
        if (io_uring_wait_cqe(&r.ring, &cqe) != 0 || !cqe || cqe->res || cqe->user_data != identity)
            throw std::runtime_error("NOP completion not witnessed");
        // Leave the actual bufferless CQE ready for the next owned group.
    }
};
struct ShutdownTestPeer {
    static Database& Native(DB& db) { return *db.NativeForTesting(); }
    static IoRetryContext& Context(DB& db) { return db.NativeForTesting()->shutdown_io_; }
    struct PauseCompactions {
        Database& native;
        std::unique_lock<std::mutex> manual;
        explicit PauseCompactions(DB& db)
            : native(*db.NativeForTesting()), manual(native.manual_compaction_mutex_) {
            {
                std::lock_guard<std::mutex> claim(native.compacting_mutex_);
                if (native.manual_compaction_active_.exchange(true, std::memory_order_acq_rel))
                    throw std::runtime_error("another manual compaction owner");
            }
            try {
                std::unique_lock<std::mutex> wait(native.compaction_cv_mutex_);
                if (!native.compaction_cv_.wait_for(wait, std::chrono::seconds(10), [&] {
                    return native.in_flight_compactions_.load(std::memory_order_acquire) == 0 &&
                           native.active_compaction_work_.load(std::memory_order_acquire) == 0;
                })) throw std::runtime_error("native read owners did not drain");
            } catch (...) { Resume(); throw; }
        }
        void Resume() noexcept {
            native.manual_compaction_active_.store(false, std::memory_order_release);
            native.compaction_cv_.notify_all(); native.flush_backlog_cv_.notify_all();
        }
        ~PauseCompactions() { Resume(); }
    };
    static bool PinsReleased(DB& db) {
        auto& native = *db.NativeForTesting();
        for (const auto& refs : native.bucket_reader_refs_)
            if (refs.load(std::memory_order_acquire)) return false;
        for (auto& shard : native.fd_cache_->shards) {
            std::lock_guard<std::mutex> lock(shard.mu);
            for (const auto& [key, entry] : shard.map) {
                (void)key;
                if (entry->refs) return false;
            }
        }
        return true;
    }
    static bool MemoryReadersReleased(DB& db) {
        auto& native = Native(db);
        {
            Database::SharedActiveSetLock lock(native.shutdown_io_, native.active_set_mutex_);
            auto* active_set = native.active_memtable_set_.load(std::memory_order_acquire);
            if (active_set && active_set->HasReaders()) return false;
        }
        std::lock_guard<std::mutex> lock(native.flush_queue_mutex_);
        for (const auto& pending : native.flush_queue_) if (pending.first->HasReaders()) return false;
        for (auto* set : native.flushing_sets_) if (set->HasReaders()) return false;
        return true;
    }
    static bool Joined(DB& db) {
        auto& native = *db.NativeForTesting();
        if (!native.shutdown_complete_.load() || native.in_flight_flushes_.load() ||
            native.in_flight_compactions_.load() || native.active_compaction_work_.load() ||
            native.shutdown_io_.retrying_requests()) return false;
        for (auto& t : native.flush_threads_) if (t.joinable()) return false;
        for (auto& t : native.compaction_threads_) if (t.joinable()) return false;
        return !native.wal_drain_thread_.joinable() && !native.wal_sync_thread_.joinable() &&
            !native.wal_retire_thread_.joinable() && !native.memtable_prepare_thread_.joinable();
    }
};
}

namespace {
using namespace axiom;
namespace fs = std::filesystem;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
void Ok(const Status& status) { if (!status.ok()) throw std::runtime_error(status.ToString()); }
template<class Predicate> bool Until(Predicate predicate) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!predicate() && std::chrono::steady_clock::now() < end) std::this_thread::yield();
    return predicate();
}
// Keep native join ownership explicit: a successful tryjoin is itself the
// join, so a failing proof never asks std::thread to join an already-reaped id.
struct Thread {
    pthread_t id{};
    bool joined = true;
    std::function<void()> run;
    void Start(std::function<void()> function) {
        run = std::move(function);
        Require(pthread_create(&id, nullptr, +[](void* opaque) -> void* {
            static_cast<Thread*>(opaque)->run(); return nullptr;
        }, this) == 0, "start fixture reader");
        joined = false;
    }
    bool joinable() const { return !joined; }
    void join() {
        if (joined) return;
        Require(pthread_join(id, nullptr) == 0, "join fixture reader"); joined = true;
    }
    int TryJoin() {
        const int result = pthread_tryjoin_np(id, nullptr);
        if (result == 0) joined = true;
        return result;
    }
};
struct Pipe {
    int fd[2]{-1, -1};
    Pipe() { Require(::pipe2(fd, O_CLOEXEC) == 0, "create held read"); }
    void Send(const void* bytes, size_t size) {
        size_t sent = 0;
        while (sent < size) {
            const auto n = ::write(fd[1], static_cast<const char*>(bytes) + sent, size - sent);
            if (n < 0 && errno == EINTR) continue;
            Require(n > 0, "release authentic pipe read"); sent += static_cast<size_t>(n);
        }
    }
    void Release() noexcept { if (fd[1] >= 0) { ::close(fd[1]); fd[1] = -1; } }
    ~Pipe() { Release(); if (fd[0] >= 0) ::close(fd[0]); }
};
struct File {
    int fd = -1;
    std::array<unsigned char, 3> bytes{0x37, 0x59, 0x8b};
    File() {
        char name[] = "/tmp/axiom-foreground-identity-file-XXXXXX";
        fd = ::mkstemp(name); Require(fd >= 0, "create ordinary file"); ::unlink(name);
        Require(::write(fd, bytes.data(), bytes.size()) == 3, "populate ordinary file");
    }
    ~File() { if (fd >= 0) ::close(fd); }
};
class Capture final : public Logger {
public:
    Capture() : Logger(LogLevel::Info) {}
    std::atomic<unsigned> integrity{0};
private:
    Status Write(LogLevel, std::string_view, std::string_view message) override {
        if (message.find("duplicate completion") != std::string_view::npos) ++integrity;
        return Status::OK();
    }
};
struct Hook {
    int pipe_fd = -1;
    int logical_fd = -1;
    bool partial = false, duplicate = false, database = false, pooled = false, cached_prefix = false;
    std::atomic<bool> armed{false}, released{false}, shape_error{false}, early_reset{false};
    std::atomic<unsigned> submissions{0}, accepted{0}, extras{0}, mappings{0}, suffix_submissions{0};
    std::atomic<pthread_t> reader{};
    std::vector<unsigned char> payload;
    uint64_t original_offset = 0;
    unsigned original_length = 0;
};
std::atomic<Hook*> active{nullptr};
Hook* LocalHook() noexcept {
    auto* h = active.load(std::memory_order_acquire);
    return h && h->armed.load(std::memory_order_acquire) &&
        pthread_equal(pthread_self(), h->reader.load(std::memory_order_acquire)) ? h : nullptr;
}
struct Observe {
    explicit Observe(Hook& hook) { Require(!active.exchange(&hook), "overlapping fixture"); }
    ~Observe() { active.store(nullptr); }
};
}

extern "C" int __real_io_uring_submit(io_uring*) noexcept;
extern "C" int __real_io_uring_submit_and_wait(io_uring*, unsigned) noexcept;
extern "C" void __real_io_uring_queue_exit(io_uring*) noexcept;
extern "C" int __wrap_io_uring_submit(io_uring* ring) noexcept {
    auto* h = LocalHook();
    if (!h) return __real_io_uring_submit(ring);
    const auto call = h->submissions.fetch_add(1);
    if (h->partial && call != 0) return -EIO;
    const unsigned head = ring->sq.sqe_head, tail = ring->sq.sqe_tail;
    const unsigned prepared = tail - head;
    if (!prepared) return __real_io_uring_submit(ring);
    if (call != 0) ++h->suffix_submissions;
    unsigned selected = head;
    if (h->cached_prefix) {
        while (selected != tail && ring->sq.sqes[selected & *ring->sq.kring_mask].off < 4096) ++selected;
        if (selected == tail) { h->shape_error = true; return -EIO; }
    }
    auto& first = ring->sq.sqes[selected & *ring->sq.kring_mask];
    const uint64_t first_identity = first.user_data;
    if (h->database && call == 0) {
        // Preserve the available bytes from the actual SST, then hold their
        // real kernel transfer on a pipe using the unchanged destination/tag.
        // Scan prefetch may start at or extend beyond EOF. Preserve that zero
        // or short completion instead of refusing the fault injection. The
        // pipe stays open until the owner observes the bad CQE, even at EOF.
        // Reopening the fd removes O_DIRECT alignment requirements for this
        // fixture's owned payload copy; production reads keep their settings.
        char link[64]; std::snprintf(link, sizeof(link), "/proc/self/fd/%d", first.fd);
        const int copy = ::open(link, O_RDONLY | O_CLOEXEC);
        h->original_offset = first.off; h->original_length = first.len;
        try { h->payload.resize(first.len); }
        catch (...) { h->shape_error = true; if (copy >= 0) ::close(copy); return -ENOMEM; }
        const ssize_t bytes = copy < 0 ? -1 : ::pread(copy, h->payload.data(), first.len, first.off);
        if (copy >= 0) ::close(copy);
        if (first.opcode != IORING_OP_READ || bytes < 0 ||
            bytes > static_cast<ssize_t>(first.len)) {
            h->shape_error = true; return -EIO;
        }
        h->payload.resize(static_cast<size_t>(bytes));
        first.fd = h->pipe_fd; first.off = UINT64_MAX;
    }
    if (h->partial) ring->sq.sqe_tail = head + 1;
    const int accepted = __real_io_uring_submit(ring);
    ring->sq.sqe_tail = tail;
    if (accepted > 0) h->accepted.fetch_add(static_cast<unsigned>(accepted));
    if ((h->duplicate || h->database) && call == 0) {
        if (accepted != static_cast<int>(prepared)) { h->shape_error = true; return accepted; }
        if (h->duplicate) {
            // File request zero must already be the first real CQE. Its
            // duplicate follows it; never replace/forge a current live tag.
            io_uring_cqe* completed = nullptr;
            if (io_uring_wait_cqe(ring, &completed) != 0 || !completed ||
                completed->user_data != first_identity || completed->res != 1) {
                h->shape_error = true; return accepted;
            }
        }
        auto* extra = io_uring_get_sqe(ring);
        if (!extra) { h->shape_error = true; return accepted; }
        io_uring_prep_nop(extra);
        io_uring_sqe_set_data64(extra, h->duplicate ? first_identity : UINT64_MAX);
        if (__real_io_uring_submit(ring) != 1) h->shape_error = true;
        else ++h->extras;
        if (h->duplicate) {
            // Both the original and its extra duplicate are visibly queued
            // before harvesting begins, including the after-final-CQE arm.
            while (io_uring_cq_ready(ring) < 2) {
                const int rc = __real_io_uring_submit_and_wait(ring, 2);
                if (rc < 0 && rc != -EINTR && rc != -EAGAIN) { h->shape_error = true; break; }
            }
        }
        // The production caller sees only its own prepared READ count. The
        // separately witnessed accepted NOP owns no destination memory.
    }
    return accepted;
}
extern "C" int __wrap_io_uring_submit_and_wait(io_uring* ring, unsigned count) noexcept {
    if (auto* h = LocalHook(); h && h->partial && h->accepted.load()) ++h->suffix_submissions;
    return __real_io_uring_submit_and_wait(ring, count);
}
extern "C" void __wrap_io_uring_queue_exit(io_uring* ring) noexcept {
    if (auto* h = LocalHook(); h && h->accepted.load() && !h->released.load()) h->early_reset = true;
    __real_io_uring_queue_exit(ring);
}
extern "C" bool RealIsPoolFd(int) noexcept asm("__real__ZN5axiom7storage8IsPoolFdEi");
extern "C" bool WrapIsPoolFd(int) noexcept asm("__wrap__ZN5axiom7storage8IsPoolFdEi");
extern "C" bool WrapIsPoolFd(int fd) noexcept {
    if (auto* h = LocalHook(); h && h->pooled && fd == h->logical_fd) return true;
    return RealIsPoolFd(fd);
}
extern "C" bool RealMapRead(int, off_t, size_t, axiom::storage::ReadExtent&)
    asm("__real__ZN5axiom7storage7MapReadEilmRNS0_10ReadExtentE");
extern "C" bool WrapMapRead(int, off_t, size_t, axiom::storage::ReadExtent&)
    asm("__wrap__ZN5axiom7storage7MapReadEilmRNS0_10ReadExtentE");
extern "C" bool WrapMapRead(int fd, off_t offset, size_t bytes, axiom::storage::ReadExtent& extent) {
    if (auto* h = LocalHook(); h && h->pooled && fd == h->logical_fd) {
        ++h->mappings;
        extent = {offset == 0 ? h->pipe_fd : h->logical_fd, offset == 0 ? -1 : offset,
                  std::min<size_t>(1, bytes), false};
        return true;
    }
    return RealMapRead(fd, offset, bytes, extent);
}

namespace {
enum class Direct { kPoint, kPrefix, kMany, kPooled, kDuplicate, kNullOwner, kStale, kOutOfRange };
void DirectCase(Direct path) {
    Pipe pipe; File file;
    IoRetryContext owner, unrelated;
    auto logger = std::make_shared<Capture>(), other_logger = std::make_shared<Capture>();
    owner.SetDiagnostics(DiagnosticContext(logger.get()));
    unrelated.SetDiagnostics(DiagnosticContext(other_logger.get()));
    unrelated.SetAbortOnInvariantViolation(true);
    Hook hook; hook.pipe_fd = pipe.fd[0]; hook.logical_fd = file.fd;
    hook.partial = path == Direct::kPrefix;
    hook.pooled = path == Direct::kPooled;
    hook.duplicate = path == Direct::kDuplicate;
    Observe observe(hook);
    std::atomic<bool> done{false};
    std::exception_ptr failure;
    const size_t count = path == Direct::kMany ? UringRead::BatchWindow() + 1 : hook.duplicate ? 2 : 3;
    std::vector<unsigned char> bytes(count, 0xa5);
    std::vector<UringRead::Request> requests(count);
    for (size_t i = 0; i < count; ++i) requests[i] = {file.fd, &bytes[i], 1, 0, -1};
    requests[hook.duplicate ? 1 : 0] = {pipe.fd[0], &bytes[hook.duplicate ? 1 : 0], 1, -1, -1};
    if (hook.pooled) requests[0] = {file.fd, bytes.data(), 3, 0, -1};
    Thread reader;
    struct Cleanup {
        Hook& hook; Pipe& pipe; Thread& reader;
        ~Cleanup() { hook.released = true; pipe.Release(); if (reader.joinable()) reader.join(); }
    } cleanup{hook, pipe, reader};
    reader.Start([&] {
        IoRetryScope inherited(&unrelated);
        try {
            Require(UringReadTestPeer::Available(), "fixture requires real io_uring");
            if (!hook.duplicate) {
                uint64_t extra = UINT64_MAX;
                if (path == Direct::kStale) {
                    unsigned char prior = 0;
                    Require(UringRead::PreadNative(file.fd, &prior, 1, 0) == 1 && prior == file.bytes[0] &&
                            UringReadTestPeer::Drained(), "prior authentic generation did not drain");
                    extra = UringReadTestPeer::PreviousIdentity();
                } else if (path == Direct::kOutOfRange) extra = UringReadTestPeer::NextIdentity(count);
                UringReadTestPeer::Extra(extra);
            }
            hook.reader = pthread_self(); hook.armed = true;
            bool integrity = false;
            IoRetryContext* explicit_owner = path == Direct::kNullOwner ? nullptr : &owner;
            if (path == Direct::kPoint || path == Direct::kNullOwner) {
                requests[0].result = UringRead::PreadNative(pipe.fd[0], bytes.data(), 1, -1,
                                                           &owner.diagnostics(), explicit_owner);
                Require(requests[0].result == -1 && errno == EILSEQ, "point integrity did not return EILSEQ");
            } else {
                UringRead::PreadBatch(requests.data(), hook.pooled ? 1 : count,
                                     &owner.diagnostics(), &integrity, explicit_owner);
                Require(integrity && errno == EILSEQ, "batch lost explicit integrity result");
                for (size_t i = 0; i < (hook.pooled ? 1 : count); ++i)
                    Require(requests[i].result == -1, "batch retained partial success");
            }
            Require(UringReadTestPeer::Drained(), "authentic read or extra CQE retained");
            Require(current_io_retry_context == &unrelated && unrelated.error() == 0,
                    "completion adopted ambient owner");
            hook.armed = false;
            std::array<unsigned char, 3> next{};
            Require(UringRead::PreadNative(file.fd, next.data(), next.size(), 0) == 3 &&
                next == file.bytes && UringReadTestPeer::Drained(), "same-thread ring/buffer reuse failed");
        } catch (...) { failure = std::current_exception(); }
        done = true;
    });
    const bool detected = Until([&] { return done.load() || logger->integrity.load() != 0; });
    const bool early = done.load();
    Require(detected && !early, "integrity detection returned before authentic held read");
    // EBUSY at the actual reader thread proves its stack/buffer ownership is
    // retained at this boundary; no elapsed-time guess supplies that proof.
    Require(reader.TryJoin() == EBUSY, "held reader already exited");
    Require((path == Direct::kNullOwner ? owner.error() == 0 : owner.error() == EILSEQ) &&
        unrelated.error() == 0 && other_logger->integrity.load() == 0,
        "wrong owner latched before authentic drain");
    hook.released = true;
    const unsigned char payload = 0xd3; pipe.Send(&payload, 1); pipe.Release();
    reader.join();
    if (failure) std::rethrow_exception(failure);
    Require(!hook.shape_error && !hook.early_reset && !hook.suffix_submissions,
            "fixture shape/reset or forbidden later submission");
    Require(bytes[hook.duplicate ? 1 : 0] == payload, "genuine borrowed buffer was not completed");
    if (hook.partial) Require(bytes[1] == 0xa5 && bytes[2] == 0xa5 && hook.accepted == 1,
                              "rejected suffix was read or fell back after integrity failure");
    if (path == Direct::kMany) Require(bytes.back() == 0xa5 && hook.accepted == UringRead::BatchWindow(),
                                     "later ring-depth wave was issued");
    if (hook.pooled) Require(hook.mappings == 1 && bytes[1] == 0xa5 && bytes[2] == 0xa5,
                            "later physical extent was read");
    if (hook.duplicate) Require(hook.extras == 1 && bytes[0] == file.bytes[0],
                               "duplicate did not follow authentic completed identity");
    std::cout << "PASS direct completion path " << static_cast<int>(path) << '\n';
}

void CompletedDuplicate() {
    File file; IoRetryContext owner; Hook hook; hook.duplicate = true; hook.released = true;
    Observe observe(hook);
    Require(UringReadTestPeer::Available() && UringReadTestPeer::Drained(), "ready duplicate requires idle ring");
    hook.reader = pthread_self(); hook.armed = true;
    unsigned char byte = 0; bool integrity = false;
    UringRead::Request request{file.fd, &byte, 1, 0, -1};
    UringRead::PreadBatch(&request, 1, nullptr, &integrity, &owner);
    hook.armed = false;
    Require(integrity && request.result == -1 && errno == EILSEQ && byte == file.bytes[0] &&
            owner.error() == EILSEQ && hook.extras == 1 && !hook.shape_error && UringReadTestPeer::Drained(),
            "ready duplicate after final authentic CQE escaped the call");
    std::cout << "PASS extra duplicate after final authentic completion\n";
}

std::string Key(unsigned i) { char text[32]; std::snprintf(text, sizeof(text), "key-%04u", i); return text; }
void Model(DB& db) {
    for (unsigned i = 0; i != 80; ++i) {
        std::vector<uint8_t> value; Ok(db.Get({}, Key(i), &value));
        Require(std::string(value.begin(), value.end()) == std::string(120, static_cast<char>('a' + i % 20)),
                "durable model changed after failed read");
    }
    std::vector<uint8_t> value; Ok(db.Get({}, "wal-only", &value));
    Require(std::string(value.begin(), value.end()) == "acknowledged", "WAL-only acknowledgement lost");
    Require(db.Get({}, "refused", &value).IsNotFound(), "failed-owner write was replayed");
}
enum class Native { kPoint, kScanPrefix, kIterator, kMultiGet };
void NativeCase(const fs::path& directory, Native path) {
    auto options = background_fixture::Options();
    auto logger = std::make_shared<Capture>(); options.logger = logger;
    std::unique_ptr<DB> db, independent;
    Ok(DB::Open(options, directory.string(), &db));
    for (unsigned i = 0; i != 80; ++i) Ok(db->Put({}, Key(i), std::string(120, static_cast<char>('a' + i % 20))));
    Ok(db->Flush()); Ok(db->Close()); db.reset();
    Ok(DB::Open(options, directory.string(), &db));
    auto pause = std::make_unique<ShutdownTestPeer::PauseCompactions>(*db);
    Ok(db->Put({}, "wal-only", "acknowledged")); Ok(db->SyncWAL());
    auto other_options = options; other_options.abort_on_invariant_violation = true;
    Ok(DB::Open(other_options, directory.string() + "-other", &independent));
    if (path == Native::kScanPrefix) {
        std::vector<uint8_t> value; Ok(db->Get({}, Key(0), &value));
        Require(value.size() == 120, "cannot warm exact leading page");
    }
    const auto before = ShutdownTestPeer::Native(*db).GetScanStats();
    const auto credits_before = IoScheduler::Instance().GetStats();
    Pipe pipe; Hook hook; hook.pipe_fd = pipe.fd[0]; hook.database = true;
    hook.cached_prefix = path == Native::kScanPrefix;
    Observe observe(hook);
    std::atomic<bool> done{false}; std::exception_ptr failure;
    Status result;
    Thread reader;
    struct Cleanup {
        Hook& hook; Pipe& pipe; Thread& reader;
        ~Cleanup() { hook.released = true; pipe.Release(); if (reader.joinable()) reader.join(); }
    } cleanup{hook, pipe, reader};
    reader.Start([&] {
        try {
            Require(UringReadTestPeer::Available(), "native fixture requires real ring");
            hook.reader = pthread_self(); hook.armed = true;
            if (path == Native::kPoint) {
                std::vector<uint8_t> value{'x'}; result = db->Get({}, Key(0), &value);
                Require(value.empty(), "Get retained failed value");
            } else if (path == Native::kMultiGet) {
                const size_t count = UringRead::BatchWindow() + 1;
                std::vector<Slice> keys(count, "wal-only"); const std::string disk = Key(0); keys.back() = disk;
                std::vector<std::vector<uint8_t>> values(count);
                std::vector<Status> statuses(count);
                result = db->MultiGet({}, keys.data(), count, values.data(), statuses.data());
                for (size_t i = 0; i < count; ++i)
                    Require(values[i].empty() && statuses[i].IsCorruption(), "MultiGet retained earlier window success");
            } else if (path == Native::kIterator) {
                auto iterator = db->NewIterator({}); iterator->SeekToFirst();
                result = iterator->status(); Require(!iterator->Valid(), "iterator exposed failed prefetch");
            } else {
                // Native ScanBuffer is the same production ScanSession path;
                // exercise a full wave with the first page already cached.
                Database::ScanBuffer output;
                result = ShutdownTestPeer::Native(*db).Scan({}, Slice{}, 100, &output);
                Require(output.entries.empty() && output.bytes.empty(), "scan cached prefix hid integrity failure");
            }
            Require(result.IsCorruption(), "public read did not report Corruption");
            Require(UringReadTestPeer::Drained(), "native failure retained CQE/SQE");
            hook.armed = false;
        } catch (...) { failure = std::current_exception(); }
        done = true;
    });
    Require(Until([&] { return done.load() || ShutdownTestPeer::Context(*db).error() == EILSEQ; }) && !done.load(),
            "native owner did not fail before genuine read release");
    Require(reader.TryJoin() == EBUSY, "native reader already exited");
    hook.released = true;
    pipe.Send(hook.payload.data(), hook.payload.size()); pipe.Release(); reader.join();
    if (failure) std::rethrow_exception(failure);
    Require(hook.extras == 1 && !hook.shape_error && !hook.early_reset && !hook.suffix_submissions,
            "native actual-NOP/held-read shape not established");
    if (path == Native::kScanPrefix) {
        const auto after = ShutdownTestPeer::Native(*db).GetScanStats();
        Require(hook.original_offset >= 4096 && after.cache_pages > before.cache_pages,
                "scan did not actually use a cached prefix before failed suffix");
    }
    const auto credits_after = IoScheduler::Instance().GetStats();
    for (const auto kind : {IoAccount::kGetRead, IoAccount::kScanRead}) {
        const auto& prior = credits_before.classes[static_cast<size_t>(kind)];
        const auto& after = credits_after.classes[static_cast<size_t>(kind)];
        Require(after.inflight == prior.inflight && after.inflight_units == prior.inflight_units &&
                after.queued == prior.queued, "native foreground capacity credit leaked");
    }
    Require(ShutdownTestPeer::PinsReleased(*db), "native failure retained fd/physical leases");
    Require(ShutdownTestPeer::MemoryReadersReleased(*db), "native failure retained memtable reader credit");
    pause.reset();
    Require(db->Resume().IsCorruption() && db->Put({}, "refused", "x").IsCorruption(),
            "failed owner admitted Resume/write");
    Ok(independent->Put({}, "independent", "alive")); Ok(independent->SyncWAL());
    Require(db->Close().IsCorruption() && db->Close().IsCorruption() && ShutdownTestPeer::Joined(*db),
            "terminal close did not retain cause/join accepted owners");
    db.reset(); Ok(DB::Open(options, directory.string(), &db)); Model(*db); Ok(db->Close());
    Ok(independent->Close()); independent.reset();
    Ok(DB::Open(other_options, directory.string() + "-other", &independent));
    std::vector<uint8_t> value; Ok(independent->Get({}, "independent", &value));
    Require(std::string(value.begin(), value.end()) == "alive", "independent owner changed");
    Ok(independent->Close());
    std::cout << "PASS native completion path " << static_cast<int>(path) << '\n';
}
void AbortPolicy() {
    int capture[2]{-1, -1}; Require(::pipe2(capture, O_CLOEXEC) == 0, "capture abort diagnostic");
    const pid_t child = ::fork();
    if (child < 0) { ::close(capture[0]); ::close(capture[1]); throw std::runtime_error("fork explicit abort policy"); }
    if (child == 0) {
        ::close(capture[0]);
        if (::dup2(capture[1], STDERR_FILENO) != STDERR_FILENO) ::_exit(5);
        ::close(capture[1]);
        rlimit limit{0, 0}; ::setrlimit(RLIMIT_CORE, &limit);
        std::shared_ptr<Logger> logger;
        if (!CreateStderrLogger(LogLevel::Error, &logger).ok()) ::_exit(6);
        Pipe pipe; IoRetryContext owner; owner.SetAbortOnInvariantViolation(true);
        owner.SetDiagnostics(DiagnosticContext(logger.get()));
        if (!UringReadTestPeer::Available()) ::_exit(3);
        UringReadTestPeer::Extra(UINT64_MAX);
        unsigned char byte = 0;
        (void)UringRead::PreadNative(pipe.fd[0], &byte, 1, -1, nullptr, &owner);
        ::_exit(4);
    }
    ::close(capture[1]);
    std::string diagnostic;
    std::array<char, 4096> bytes{};
    for (;;) {
        const ssize_t count = ::read(capture[0], bytes.data(), bytes.size());
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        diagnostic.append(bytes.data(), static_cast<size_t>(count));
    }
    ::close(capture[0]);
    int status = 0;
    const pid_t waited = ::waitpid(child, &status, 0);
    // Re-emit every child byte so the native gate can independently scan all
    // diagnostics; SIGABRT alone would also accept an unrelated setup failure.
    std::cerr << diagnostic;
    Require(waited == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT &&
        diagnostic.find("[uring] foreign, out-of-range or duplicate completion ") != std::string::npos &&
        diagnostic.find("tag seq=4294967295 idx=4294967295, expected seq=1") != std::string::npos &&
        diagnostic.find("retaining accepted buffers through authentic completion; reopen required") != std::string::npos &&
        diagnostic.find("Sanitizer") == std::string::npos && diagnostic.find("runtime error:") == std::string::npos,
        "explicit owner abort did not have the exact clean completion-identity witness");
}

}
int main() {
    ::alarm(100);
    char name[] = "/tmp/axiom-foreground-identity-XXXXXX";
    const char* directory = ::mkdtemp(name); if (!directory) return 2;
    try {
        Require(::setenv("AXIOM_URING_READ", "1", 1) == 0 && ::setenv("AXIOM_SCAN_URING", "1", 1) == 0 &&
            ::setenv("AXIOM_URING_SQPOLL", "0", 1) == 0 && ::setenv("AXIOM_URING_IOPOLL", "0", 1) == 0,
            "select existing correctness transport arms");
        AbortPolicy();
        for (const auto path : {Direct::kPoint, Direct::kPrefix, Direct::kMany, Direct::kPooled,
                                Direct::kDuplicate, Direct::kNullOwner, Direct::kStale, Direct::kOutOfRange}) DirectCase(path);
        CompletedDuplicate();
        for (const auto path : {Native::kPoint, Native::kScanPrefix, Native::kIterator, Native::kMultiGet})
            NativeCase(fs::path(directory) / std::to_string(static_cast<int>(path)), path);
        fs::remove_all(directory);
        std::cout << "PASS foreground completion identity, authentic drain, owner isolation and database recovery\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << directory << '\n'; return 1;
    }
}
