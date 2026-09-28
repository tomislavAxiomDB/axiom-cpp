#include "optional_compaction_io.h"
#include "compaction_read_pipeline.h"
#include "async_page_writer.h"

#include <atomic>
#include <cstring>
#include <filesystem>
#include <iostream>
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
}

int main() {
    try {
        ::setenv("AXIOM_IO_SCHED_MODE", "off", 1);
        DynamicShare();
        RequiredReadBypassesWaitingOptional();
        RequiredWriterBypassesWaitingOptional();
        std::cout << "optional payload I/O yields before shared queues; required work and completions progress\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; return 1;
    }
}
