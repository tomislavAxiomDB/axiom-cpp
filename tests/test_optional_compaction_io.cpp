#include "optional_compaction_io.h"
#include "compaction_read_pipeline.h"
#include "compaction_executor.h"
#include "async_page_writer.h"

#include <atomic>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <fcntl.h>
#include <unistd.h>

namespace {
using Gate = axiom::OptionalCompactionIo;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
template<class P> bool Until(P predicate) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!predicate() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return predicate();
}
struct Join {
    std::thread& thread;
    Gate::Permit& held;
    std::function<void()> drain = {};
    ~Join() { held.Reset(); if (thread.joinable()) thread.join(); if (drain) drain(); }
};
struct File {
    std::string path;
    int fd = -1;
    File() {
        path = (std::filesystem::temp_directory_path() / "axiom-optional-io.XXXXXX").string();
        fd = ::mkstemp(path.data());
        Require(fd >= 0, "mkstemp");
    }
    ~File() { if (fd >= 0) ::close(fd); if (!path.empty()) ::unlink(path.c_str()); }
};
struct Buffer {
    void* data = nullptr;
    Buffer() { Require(::posix_memalign(&data, 4096, 4096) == 0, "aligned buffer"); }
    ~Buffer() { std::free(data); }
};

void DynamicShare() {
    std::atomic<double> share{0};
    Gate gate([&] { return share.load(); });
    Gate::Capacity capacity(&gate, 8192);
    auto held = gate.Acquire(4096);
    std::atomic<bool> acquired{false};
    std::thread worker([&] { auto permit = gate.Acquire(4096); acquired.store(true); });
    Join join{worker, held};
    Require(Until([&] { return gate.GetStats().waits != 0; }) && !acquired.load(),
            "zero share did not restrict optional overlap");
    share.store(1); // Newly required progress, or competing traffic disappears.
    Require(Until([&] { return acquired.load(); }), "waiting producer did not resample feedback");
    worker.join();
    Require(gate.GetStats().peak_inflight == 8192, "released restriction did not admit overlap");
    held.Reset();
    auto wide = gate.Acquire(16384);
    Require(gate.GetStats().inflight == 16384, "wide request lost forward progress");
}

void PressureSelectionReceivesReadyWork() {
    std::atomic<bool> release{false}, first_ready{false}, second_ready{false};
    std::atomic<unsigned> feedback_calls{0};
    Gate gate([&]() -> Gate::Control {
        feedback_calls.fetch_add(1);
        return release.load() ? Gate::Control{1} : Gate::Control{0, 0};
    }, Gate::Scheduling::kReadyPriority);
    Gate::Capacity capacity(&gate, 8192);
    std::thread producer([&] {
        auto first = gate.Acquire(4096);
        first_ready.store(true);
        // The first request is still outstanding. Neither a zero per-merge
        // rate nor a zero share may hide this second request from IoScheduler.
        auto second = gate.Acquire(4096);
        second_ready.store(true);
        while (!release.load()) std::this_thread::yield();
    });
    const bool ready = Until([&] { return second_ready.load(); });
    const auto held = gate.GetStats();
    release.store(true); // Also releases the old rate/share path on failure.
    producer.join();
    Require(ready && first_ready.load() && feedback_calls.load() == 0 &&
            held.inflight == 8192 && held.peak_inflight == 8192 &&
            held.capacity == 8192 && held.admitted_bytes == 8192 &&
            held.waits == 0 && held.rate_waits == 0 && gate.GetStats().inflight == 0,
            "per-merge pacing hid ready work from shared pressure selection");
}

void PressureProgressFollowsPermitOwnership() {
    using Pressure = axiom::ScanCompactionPressure;
    Pressure pressure;
    std::atomic<unsigned> observations{0};
    Gate gate([] { return Gate::Control{0, 0}; }, Gate::Scheduling::kReadyPriority,
              &pressure, 128u << 10, [&] { observations.fetch_add(1); });
    Gate::Capacity capacity(&gate, 2u << 20);
    auto read = gate.Acquire(1u << 20);
    auto write = gate.Acquire((128u << 10) + 4096, Pressure::kWrite);
    auto moved = std::move(write);
    Require(pressure.GetStats().compaction_outstanding[Pressure::kRead] == 8 &&
            pressure.GetStats().compaction_outstanding[Pressure::kWrite] == 2 &&
            observations.load() == 1,
            "permit did not retain separate transfer charges or pressure observation");
    moved.Disarm(); // Queue owns settlement, including a short/error result.
    gate.Release((128u << 10) + 4096, Pressure::kWrite);
    read.Reset();
    gate.Release(0);
    const auto stats = pressure.GetStats();
    Require(stats.compaction_outstanding[0] == 0 && stats.compaction_outstanding[1] == 0 &&
            gate.GetStats().inflight == 0,
            "moved/disarmed permit did not return its original transfer charge");
}

void RequiredReadBypassesWaitingOptional() {
    File file;
    Buffer expected, optional, required;
    std::memset(expected.data, 0x6b, 4096);
    Require(::pwrite(file.fd, expected.data, 4096, 0) == 4096, "fixture write");
    axiom::CompactionReadPipeline pipeline(2);
    Require(pipeline.available(), "io_uring unavailable");
    Gate gate([] { return 0.0; });
    Gate::Capacity capacity(&gate, 8192);
    auto held = gate.Acquire(4096);
    std::atomic<uint64_t> optional_token{0};
    std::thread worker([&] {
        optional_token.store(pipeline.Submit(file.fd, optional.data, 4096, 0, &gate));
    });
    Join join{worker, held, [&] { if (optional_token.load()) pipeline.Wait(optional_token.load()); }};
    Require(Until([&] { return gate.GetStats().waits != 0; }), "optional read did not wait");
    Require(pipeline.GetStats().submitted == 0 && pipeline.GetStats().active == 0,
            "waiting optional read occupied shared pipeline capacity");
    const auto token = pipeline.Submit(file.fd, required.data, 4096, 0);
    Require(token != 0 && Until([&] { return pipeline.GetStats().completed == 1; }),
            "required read blocked behind optional admission");
    Require(pipeline.Wait(token) == 4096 && std::memcmp(required.data, expected.data, 4096) == 0,
            "required read bytes");
    held.Reset();
    Require(Until([&] { return pipeline.GetStats().completed == 2; }), "optional read did not resume");
    worker.join();
    Require(gate.GetStats().inflight == 0, "permit retained until cursor consumption instead of CQE");
    Require(optional_token.load() != 0 && pipeline.Wait(optional_token.load()) == 4096 &&
                std::memcmp(optional.data, expected.data, 4096) == 0, "optional read bytes");
    Require(pipeline.Wait(optional_token.load()) == -1, "completed token reused");
}

void RequiredWriterBypassesWaitingOptional() {
    File optional_file, required_file;
    Gate gate([] { return 0.0; });
    Gate::Capacity capacity(&gate, 4096);
    axiom::AsyncPageWriter optional(4096, 2, axiom::IoAccount::kCompactWrite,
        axiom::AsyncPageWriter::RecyclePolicy::kDiscardAfterWrite,
        axiom::AsyncPageWriter::WriteMode::kSequential, &gate);
    axiom::AsyncPageWriter required(4096, 2);
    auto held = gate.Acquire(4096);
    auto* bytes = optional.Acquire();
    std::memset(bytes, 0x53, 4096);
    std::atomic<bool> submitted{false};
    std::thread worker([&] { optional.Submit(optional_file.fd, bytes, 4096); submitted.store(true); });
    Join join{worker, held};
    Require(Until([&] { return gate.GetStats().waits != 0; }) && !submitted.load(),
            "optional writer not held before queue publication");
    auto* other = required.Acquire();
    std::memset(other, 0x27, 4096);
    required.Submit(required_file.fd, other, 4096);
    Require(required.Drain() == 0, "required flush writer blocked");
    held.Reset();
    Require(Until([&] { return submitted.load(); }), "optional write never submitted");
    worker.join();
    Require(optional.Drain() == 0 && gate.GetStats().inflight == 0, "optional write did not settle");
    Buffer check;
    Require(::pread(optional_file.fd, check.data, 4096, 0) == 4096, "output readback");
    for (size_t i = 0; i < 4096; ++i)
        Require(static_cast<uint8_t*>(check.data)[i] == 0x53, "optional output changed");
}

void RequiredRangeRunsWhileAllOptionalRangesWait(bool byte_wait) {
    // This is the missing dependency test: submit through the real shared
    // range executor, not from a privileged test thread outside that pool.
    // Two optional batches together may use only3 of4 existing lanes.
    File file;
    Buffer expected;
    std::memset(expected.data, 0x39, 4096);
    Require(::pwrite(file.fd, expected.data, 4096, 0) == 4096, "range fixture write");
    axiom::CompactionExecutor executor(4, 4, 8, axiom::OptionalCompactionMode::kPaced);
    std::atomic<bool> release{false};
    Gate gate([&]() -> Gate::Control {
        if (release.load()) return 1;
        return byte_wait ? Gate::Control{1, 0} : Gate::Control{0};
    });
    Gate::Capacity capacity(&gate, 4096);
    auto held = byte_wait ? Gate::Permit{} : gate.Acquire(4096);
    std::atomic<unsigned> optional_done{0}, required_done{0}, caught{0};
    std::atomic<bool> failed{false}, required_returned{false};
    auto optional_job = [&](bool inject_error) {
        try {
            executor.Run(16, [&](size_t ordinal) {
                auto permit = gate.Acquire(4096);
                optional_done.fetch_add(1);
                if (inject_error && ordinal == 0)
                    throw std::runtime_error("held optional range error");
            }, axiom::CompactionExecutor::WorkClass::kOptional);
        } catch (const std::runtime_error&) {
            if (inject_error) caught.fetch_add(1); else failed.store(true);
        } catch (...) { failed.store(true); }
    };
    std::thread first([&] { optional_job(true); });
    std::thread second([&] { optional_job(false); });
    const bool optional_held = Until([&] { return gate.GetStats().waits == 3; });
    std::thread required([&] {
        try {
            executor.Run(8, [&](size_t) {
                Buffer read;
                auto* pipeline = executor.read_pipeline();
                const auto token = pipeline->Submit(file.fd, read.data, 4096, 0);
                if (!token || pipeline->Wait(token) != 4096 ||
                    std::memcmp(read.data, expected.data, 4096) != 0)
                    failed.store(true);
                required_done.fetch_add(1);
            });
        } catch (...) { failed.store(true); }
        required_returned.store(true);
    });
    const bool independent = Until([&] { return required_returned.load(); }) &&
        optional_done.load() == 0 && gate.GetStats().admitted_bytes == (byte_wait ? 0 : 4096) &&
        executor.GetStats().optional_workers == 3;
    release.store(true);
    held.Reset(); // Always release test gates before reporting a failure.
    first.join(); second.join(); required.join();
    const auto stats = executor.GetStats();
    Require(optional_held && independent && !failed.load() && caught.load() == 1 &&
        optional_done.load() == 32 && required_done.load() == 8 &&
        stats.peak_workers == 4 && stats.peak_optional_workers == 3 &&
        stats.optional_workers == 0 && stats.active_workers == 0 && stats.queued_tasks == 0,
        "required range depended on optional release or global range bound changed");
}

void ByteScheduleAccounting() {
    axiom::CompactionBytePacer pacer;
    pacer.SetLimit(1000000, 0);
    Require(pacer.WaitNs(0, 1000000000) == 0, "initial burst unavailable");
    pacer.Admit(10000, 0); //2KB allowance minus10KB issue:8ms debt.
    Require(pacer.WaitNs(0, 1000000000) == 8000000, "wide request not fully charged");
    pacer.SetLimit(2000000, 2000000);
    Require(pacer.WaitNs(2000000, 1000000000) == 3000000,
            "rate change erased issued-byte debt");
    Require(pacer.WaitNs(5000000, 1000000000) == 0, "debt never cleared");
    pacer.Admit(10000, 100000000000ull);
    Require(pacer.WaitNs(100000000000ull, 1000000000) == 3000000,
            "idle time banked an unbounded burst");
    pacer.SetLimit(0, 100000000000ull);
    Require(pacer.WaitNs(200000000000ull, 1000000000) == 1000000000,
            "zero budget accidentally meant unrestricted");
    bool refused = false;
    try { pacer.Admit(1, 200000000000ull); } catch (const std::logic_error&) { refused = true; }
    Require(refused, "zero-budget issue allowed");
    pacer.SetLimit(std::nullopt, 200000000000ull);
    Require(pacer.WaitNs(200000000000ull, 1000000000) == 0,
            "actual dependency retained optional debt");
    pacer.Admit(UINT64_MAX, 200000000000ull);
    refused = false;
    try { pacer.SetLimit(std::numeric_limits<double>::infinity(), 200000000000ull); }
    catch (const std::invalid_argument&) { refused = true; }
    Require(refused, "nonfinite limit accepted");
    refused = false;
    try { pacer.SetLimit(-1, 200000000000ull); }
    catch (const std::invalid_argument&) { refused = true; }
    Require(refused, "negative limit accepted");
    refused = false;
    try { pacer.WaitNs(1, 100); } catch (const std::logic_error&) { refused = true; }
    Require(refused, "clock reversal accepted");
}

void LegacyRetainsEveryRangeLane() {
    axiom::CompactionExecutor executor(4, 4, 8, axiom::OptionalCompactionMode::kLegacy);
    std::atomic<unsigned> entered{0};
    std::atomic<bool> release{false};
    std::thread job([&] {
        executor.Run(4, [&](size_t) {
            entered.fetch_add(1);
            while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }, axiom::CompactionExecutor::WorkClass::kOptional);
    });
    const bool all_entered = Until([&] { return entered.load() == 4; });
    release.store(true); job.join();
    Require(all_entered && executor.optional_worker_limit() == 4 &&
        executor.GetStats().peak_optional_workers == 4,
        "legacy optional merge inherited paced worker reservation");
}

void CompletionDoesNotRefundIssuedBytes() {
    std::atomic<bool> required{false};
    Gate gate([&]() -> Gate::Control {
        return required.load() ? Gate::Control{1} : Gate::Control{1, 4096};
    });
    Gate::Capacity capacity(&gate, 8192);
    auto held = gate.Acquire(65536); //A completion must not erase ~16s of issue debt.
    held.Reset();
    std::atomic<bool> acquired{false};
    std::thread next([&] { auto permit = gate.Acquire(4096); acquired.store(true); });
    const bool paced = Until([&] { return gate.GetStats().rate_waits != 0; }) && !acquired.load();
    required.store(true);
    const bool resumed = Until([&] { return acquired.load(); });
    next.join();
    Require(paced && resumed && gate.GetStats().inflight == 0,
            "completion erased issue accounting or dependency release failed");
}
}

int main() {
    try {
        ::setenv("AXIOM_IO_SCHED_MODE", "off", 1);
        DynamicShare();
        PressureSelectionReceivesReadyWork();
        PressureProgressFollowsPermitOwnership();
        RequiredReadBypassesWaitingOptional();
        RequiredWriterBypassesWaitingOptional();
        RequiredRangeRunsWhileAllOptionalRangesWait(false);
        RequiredRangeRunsWhileAllOptionalRangesWait(true);
        ByteScheduleAccounting();
        LegacyRetainsEveryRangeLane();
        CompletionDoesNotRefundIssuedBytes();
        std::cout << "optional payload I/O yields before shared queues; required work and completions progress\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; return 1;
    }
}
