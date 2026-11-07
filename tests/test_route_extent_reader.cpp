#include "route_extent_reader.h"
#include "compaction_route_pipeline.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <sys/mman.h>
#include <unistd.h>

namespace {
void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
struct Extent { uint64_t file_offset; uint32_t records; uint32_t next; };
struct Buffer {
    std::atomic<unsigned>& live;
    void* data = MAP_FAILED;
    explicit Buffer(std::atomic<unsigned>& count) : live(count) {
        data = ::mmap(nullptr, 4096, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (data == MAP_FAILED) throw std::bad_alloc();
        ++live;
    }
    ~Buffer() { ::munmap(data, 4096); --live; }
};
struct File {
    int fd = -1;
    File() {
        char path[] = "/tmp/axiom-route-read-XXXXXX";
        fd = ::mkstemp(path);
        Require(fd >= 0, "create fixture file");
        ::unlink(path);
    }
    ~File() { if (fd >= 0) ::close(fd); }
};

// Hold one actual read while another reaches pread. The parent must retain
// buffers/output and wait for the held operation on both success and failure.
void Check(bool fail_second) {
    using namespace axiom;
    File file;
    constexpr std::array<Extent, 3> extents{{{0, 7, 1}, {4096, 11, 2}, {8192, 5, UINT32_MAX}}};
    std::array<uint64_t, 23> hashes{};
    std::array<uint8_t, 23> masks{};
    alignas(4096) std::array<uint8_t, 4096> payload{};
    size_t at = 0;
    for (const auto& extent : extents) {
        for (size_t i = 0; i < extent.records; ++i, ++at) {
            const uint64_t hash = 1000 + at;
            std::memcpy(payload.data() + i * 9, &hash, 8);
            payload[i * 9 + 8] = static_cast<uint8_t>(at + 1);
        }
        Require(::pwrite(file.fd, payload.data(), payload.size(), extent.file_offset) == 4096,
                "write fixture extent");
    }
    CompactionRoutePipeline pool(3);
    auto batch = pool.CreateBatch();
    std::mutex mutex;
    std::condition_variable changed;
    bool first_entered = false, second_read = false, release = false;
    std::atomic<bool> published{false}, exited{false};
    std::atomic<unsigned> buffers{0};
    uint32_t next = 123;
    pool.Submit(batch, [&] {
        try {
            next = detail::ReadRouteExtentChain(
                extents.data(), extents.size(), 0, hashes.size(), 3,
                [&](size_t, auto& claim) {
                    Buffer buffer(buffers);
                    while (auto job = claim()) {
                        if (job->extent.file_offset == 0) {
                            std::unique_lock<std::mutex> lock(mutex);
                            first_entered = true; changed.notify_all();
                            changed.wait(lock, [&] { return release; });
                        }
                        const ssize_t got = ::pread(file.fd, buffer.data, 4096,
                                                    job->extent.file_offset);
                        Require(got == 4096, "read fixture extent");
                        if (job->extent.file_offset == 4096) {
                            { std::lock_guard<std::mutex> lock(mutex); second_read = true; }
                            changed.notify_all();
                            if (fail_second) throw std::runtime_error("injected read refusal");
                        }
                        auto* bytes = static_cast<const uint8_t*>(buffer.data);
                        for (size_t i = 0; i < job->extent.records; ++i) {
                            std::memcpy(&hashes[job->output + i], bytes + i * 9, 8);
                            masks[job->output + i] = bytes[i * 9 + 8];
                        }
                    }
                }, [&](size_t lanes, const auto& read_lane) {
                    pool.RunCooperatively(lanes, read_lane);
                });
            published = true;
        } catch (...) { exited = true; throw; }
        exited = true;
    });
    bool progressed, held;
    {
        std::unique_lock<std::mutex> lock(mutex);
        progressed = changed.wait_for(lock, std::chrono::seconds(3),
            [&] { return first_entered && second_read; });
        held = !published.load() && !exited.load() && buffers.load() > 0;
        // Always release before checking: failure cannot strand the pool.
        release = true;
    }
    changed.notify_all();
    bool failed = false;
    try { pool.Wait(batch); } catch (const std::runtime_error&) { failed = true; }
    Require(progressed, "independent read did not execute while first was held");
    Require(held, "publication or buffer retirement preceded the read join");
    Require(buffers.load() == 0 && pool.pending_tasks() == 0,
            "accepted reads or buffers survived completion");
    Require(failed == fail_second && published.load() == !fail_second,
            "incorrect read failure/publication result");
    if (failed) Require(next == 123, "failed read advanced caller cursor");
    else {
        Require(next == UINT32_MAX, "read lost chain endpoint");
        for (size_t i = 0; i < hashes.size(); ++i)
            Require(hashes[i] == 1000 + i && masks[i] == i + 1,
                    "hash/provenance pairing or output interval changed");
    }
}

void CheckBounds() {
    using namespace axiom::detail;
    for (size_t workers : {1u, 2u, 3u, 24u})
        for (size_t blocks : {0u, 1u, 2u, 100u})
            for (size_t block : {4096u, 65536u, 1048576u})
                for (uint64_t spare : {UINT64_C(0), UINT64_C(8192),
                         UINT64_C(77823), UINT64_C(77824), UINT64_C(12500000), UINT64_MAX}) {
                    const auto plan = PlanRouteExtentRead(blocks, block, workers, spare);
                    Require(plan.extra_bytes <= spare, "read plan enlarged reservation");
                    Require(plan.lanes >= 1 && plan.lanes <= workers &&
                        (blocks == 0 || plan.lanes <= blocks), "read plan exceeded live work/workers");
                    Require(plan.lanes == 1 ? plan.extra_bytes == 0 :
                        plan.extra_bytes == (plan.lanes - 1) * block +
                                            (plan.lanes + 1) * 4096,
                        "read buffers or task controls were not charged");
                }
    Require(PlanRouteExtentRead(2, SIZE_MAX, 2, UINT64_MAX).lanes == 1,
            "read-plan arithmetic overflow");
    std::array<Extent, 2> chain{{{0, 7, 1}, {4096, 3, UINT32_MAX}}};
    auto drain = [](size_t, auto& claim) { while (claim()) {} };
    auto dispatch = [](size_t, const auto&) { throw std::logic_error("unexpected dispatch"); };
    Require(ReadRouteExtentChain(chain.data(), chain.size(), 0, 7, 1, drain, dispatch) == 1,
            "partial slice consumed next extent");
    for (size_t records : {6u, 8u, 11u}) {
        bool failed = false;
        try { ReadRouteExtentChain(chain.data(), chain.size(), 0, records, 1, drain, dispatch); }
        catch (const RouteExtentReadInvariant&) { failed = true; }
        Require(failed, "invalid/truncated chain accepted");
    }
}
}  // namespace

int main() {
    try { CheckBounds(); Check(false); Check(true); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    std::cout << "route extent reads: independent I/O, joined failure, exact provenance and memory bounds PASS\n";
}
