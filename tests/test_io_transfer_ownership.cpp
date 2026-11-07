#include "async_page_writer.h"
#include "compaction_read_pipeline.h"
#include "wal_write_pipeline.h"

#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace axiom {
struct PressureIoGateTestPeer {
    static bool Hold(PressureIoGate& gate) { return gate.TryOwn(); }
    static void Release(PressureIoGate& gate) { gate.PassSelection(); }
};
struct IoSchedulerTestPeer {
    static PressureIoGate& Gate() { return IoScheduler::Instance().pr_gate_; }
};
}

namespace {
using namespace axiom;
constexpr size_t kPage = 4096;
constexpr size_t kBytes = WalWritePipeline::kBlock;
struct HeldWrite {
    std::atomic<int> fd{-1};
    std::atomic<bool> entered{false}, released{false};
};
std::array<HeldWrite, 2> held;
void BeforeWrite(int fd) {
    for (auto& h : held) if (h.fd.load() == fd) {
        h.entered.store(true);
        while (!h.released.load()) std::this_thread::yield();
    }
}
void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
template<class Predicate> void Await(Predicate predicate, const char* message) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!predicate() && std::chrono::steady_clock::now() < end) std::this_thread::yield();
    Require(predicate(), message);
}
struct File {
    int fd;
    explicit File(const std::string& path) : fd(storage::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600)) {
        Require(fd >= 0, "create transfer fixture file");
    }
    ~File() { if (fd >= 0) storage::close(fd); }
};
struct ReleaseWrites {
    ReleaseWrites(int a, int b) {
        for (auto& h : held) { h.entered = false; h.released = false; }
        held[0].fd = a; held[1].fd = b;
    }
    ~ReleaseWrites() {
        for (auto& h : held) { h.released = true; h.fd = -1; }
    }
};
uint64_t Inflight(IoAccount::Class c) { return IoScheduler::Instance().GetStats().pr_inflight[c]; }
void VerifyBytes(int fd, uint8_t value) {
    std::array<uint8_t, kBytes> bytes{};
    Require(storage::pread(fd, bytes.data(), bytes.size(), 0) == ssize_t(bytes.size()), "read completed file");
    Require(std::all_of(bytes.begin(), bytes.end(), [value](uint8_t b) { return b == value; }),
            "transfer ownership changed written bytes");
}
void PageWriters(const std::string& root, AsyncPageWriter::WriteMode mode) {
    File a(root + "-a"), b(root + "-b");
    AsyncPageWriter first(kBytes, 2, IoAccount::kFlushWrite,
        AsyncPageWriter::RecyclePolicy::kDiscardAfterWrite, mode, nullptr, nullptr, nullptr, kPage);
    AsyncPageWriter second(kBytes, 2, IoAccount::kFlushWrite,
        AsyncPageWriter::RecyclePolicy::kDiscardAfterWrite, mode, nullptr, nullptr, nullptr, 4 * kPage);
    // On every assertion/unwind, release the syscall holds BEFORE writers join.
    ReleaseWrites release(a.fd, b.fd);
    auto submit = [&](AsyncPageWriter& writer, int fd, uint8_t value) {
        auto* buffer = writer.Acquire(); std::memset(buffer, value, kBytes);
        if (mode == AsyncPageWriter::WriteMode::kSequential) writer.Submit(fd, buffer, kBytes);
        else writer.SubmitAt(fd, buffer, kBytes, 0);
    };
    submit(first, a.fd, 0x31);
    Await([] { return held[0].entered.load(); }, "first writer did not issue");
    submit(second, b.fd, 0x72);
    Await([] { return held[1].entered.load(); }, "second writer did not issue independently");
    Require(Inflight(IoAccount::kFlushWrite) == kBytes / kPage + kBytes / (4 * kPage),
            "queued page writers lost their individual transfer capabilities");
    held[1].released = true;
    Require(second.Drain() == 0 && Inflight(IoAccount::kFlushWrite) == kBytes / kPage,
            "second writer completion returned first writer's charge");
    held[0].released = true;
    Require(first.Drain() == 0 && Inflight(IoAccount::kFlushWrite) == 0, "writer charges did not drain");
    VerifyBytes(a.fd, 0x31); VerifyBytes(b.fd, 0x72);
}
void WalRotation(const std::string& root) {
    File a(root + "-a"), b(root + "-b");
    WalWritePipeline pipeline(a.fd, kPage);
    ReleaseWrites release(a.fd, b.fd);
    std::array<uint8_t, kBytes> bytes;
    bytes.fill(0x41);
    Require(!pipeline.Append(bytes.data(), bytes.size()), "first WAL append failed");
    Await([] { return held[0].entered.load(); }, "first WAL file did not issue");
    Require(!pipeline.Detach() && !pipeline.AdoptFile(b.fd, 4 * kPage), "WAL rotation failed");
    bytes.fill(0x82);
    Require(!pipeline.Append(bytes.data(), bytes.size()), "second WAL append failed");
    Await([] { return held[1].entered.load(); }, "rotation waited for the older WAL file");
    Require(Inflight(IoAccount::kWalWrite) == kBytes / kPage + kBytes / (4 * kPage),
            "WAL rotation replaced a queued descriptor's transfer capability");
    held[1].released = true;
    Require(!pipeline.WaitFdIdle(b.fd) && Inflight(IoAccount::kWalWrite) == kBytes / kPage,
            "new WAL completion returned the older file's charge");
    held[0].released = true;
    Require(!pipeline.Drain() && Inflight(IoAccount::kWalWrite) == 0, "WAL charges did not drain");
    VerifyBytes(a.fd, 0x41); VerifyBytes(b.fd, 0x82);
}
void QueuedReads(const std::string& root) {
    File a(root + "-a"), b(root + "-b");
    alignas(kPage) std::array<uint8_t, kBytes> first{}, second{};
    first.fill(0x14); second.fill(0x27);
    Require(storage::pwrite(a.fd, first.data(), first.size(), 0) == ssize_t(kBytes) &&
            storage::pwrite(b.fd, second.data(), second.size(), 0) == ssize_t(kBytes),
            "seed queued-read fixture");
    first.fill(0); second.fill(0);
    IoRetryContext owner_a, owner_b;
    // Error ownership is deliberately different from the explicit source
    // capability: importing/reading a foreign device must use the source.
    owner_a.SetMaxTransferBytes(4 * kPage); owner_b.SetMaxTransferBytes(kPage);
    CompactionReadPipeline pipeline(2);
    Require(pipeline.available(), "queued-read fixture requires io_uring");
    struct Admissions {
        bool held = true;
        std::vector<std::thread> threads;
        Admissions() {
            Require(PressureIoGateTestPeer::Hold(IoSchedulerTestPeer::Gate()), "hold read admission boundary");
        }
        void Release() {
            if (held) { held = false; PressureIoGateTestPeer::Release(IoSchedulerTestPeer::Gate()); }
        }
        void Join() { Release(); for (auto& thread : threads) if (thread.joinable()) thread.join(); }
        ~Admissions() { Join(); }
    } admissions;
    CompactionReadPipeline::Token tokens[2]{};
    std::exception_ptr failures[2];
    admissions.threads.emplace_back([&] {
        try { tokens[0] = pipeline.SubmitOwned(a.fd, first.data(), first.size(), 0, &owner_a, nullptr, kPage); }
        catch (...) { failures[0] = std::current_exception(); }
    });
    Await([] { return IoScheduler::Instance().GetStats().pr_outstanding[IoAccount::kCompactRead] == kBytes / kPage; },
          "first queued read lost the source device's capability");
    admissions.threads.emplace_back([&] {
        try { tokens[1] = pipeline.SubmitOwned(b.fd, second.data(), second.size(), 0, &owner_b, nullptr, 4 * kPage); }
        catch (...) { failures[1] = std::current_exception(); }
    });
    Await([] { return IoScheduler::Instance().GetStats().pr_outstanding[IoAccount::kCompactRead] ==
                      kBytes / kPage + kBytes / (4 * kPage); },
          "second queued read replaced the first source's capability");
    admissions.Join();
    for (auto& failure : failures) if (failure) std::rethrow_exception(failure);
    Require(tokens[0] && tokens[1] && pipeline.Wait(tokens[0]) == ssize_t(kBytes) &&
            pipeline.Wait(tokens[1]) == ssize_t(kBytes), "accepted queued reads did not complete");
    Require(Inflight(IoAccount::kCompactRead) == 0 &&
            IoScheduler::Instance().GetStats().pr_outstanding[IoAccount::kCompactRead] == 0,
            "queued reads leaked transfer charges");
    Require(std::all_of(first.begin(), first.end(), [](uint8_t b) { return b == 0x14; }) &&
            std::all_of(second.begin(), second.end(), [](uint8_t b) { return b == 0x27; }),
            "queued reads changed source bytes");
}
} // namespace

extern "C" ssize_t __real_pwrite(int, const void*, size_t, off_t);
extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" ssize_t __wrap_pwrite(int fd, const void* data, size_t size, off_t offset) {
    BeforeWrite(fd); return __real_pwrite(fd, data, size, offset);
}
extern "C" ssize_t __wrap_write(int fd, const void* data, size_t size) {
    BeforeWrite(fd); return __real_write(fd, data, size);
}

int main() {
    char pattern[] = "/tmp/axiom-transfer-ownership-XXXXXX";
    const char* made = ::mkdtemp(pattern);
    if (!made) return 1;
    const std::string root(made);
    try {
        Require(::setenv("AXIOM_IO_SCHED_MODE", "pressure", 1) == 0, "set fixture scheduler mode");
        Require(IoScheduler::Instance().mode() == IoScheduler::Mode::kPressure, "fixture requires pressure mode");
        PageWriters(root + "/sequential", AsyncPageWriter::WriteMode::kSequential);
        PageWriters(root + "/pooled", AsyncPageWriter::WriteMode::kDisjointOffsets);
        WalRotation(root + "/wal");
        QueuedReads(root + "/read");
        std::filesystem::remove_all(root);
        std::cout << "PASS retained transfer capabilities and exact completion charges\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        std::filesystem::remove_all(root);
        return 1;
    }
}
