#include "replay_batch.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <vector>
#include <unistd.h>

namespace {
using namespace axiom::detail;
void Require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
uint64_t Hash(uint64_t x) {
    x += UINT64_C(0x9e3779b97f4a7c15);
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}
void Concurrency(ReplayWorkers& workers) {
    std::promise<void> release, entered, independent;
    auto allowed = release.get_future().share();
    auto held = entered.get_future();
    auto other = independent.get_future();
    std::atomic<unsigned> completed{0};
    auto run = std::async(std::launch::async, [&] {
        workers.Run([&](size_t lane) {
            if (lane == 1) { entered.set_value(); allowed.wait(); }
            if (lane == 3) independent.set_value();
            completed.fetch_add(1);
        });
    });
    const bool started = held.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    const bool progressed = other.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    const bool waited = run.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready;
    release.set_value();
    run.get();
    Require(started && progressed && waited && completed == 4,
            "independent lanes serialized or publication escaped the completion barrier");
    completed = 0;
    bool failed = false;
    try {
        workers.Run([&](size_t lane) {
            completed.fetch_add(1);
            if (lane == 2) throw std::runtime_error("injected lane failure");
        });
    } catch (const std::runtime_error&) { failed = true; }
    Require(failed && completed == 4, "worker failure escaped before draining all lanes");
    workers.Run([&](size_t) { completed.fetch_add(1); });
    Require(completed == 8, "executor cannot resume after a drained failure");
}
void Sort(ReplayBatchWorkspace& workspace) {
    Require(workspace.capacity() > 1000000 && workspace.capacity() < 2500000,
            "CPU batch no longer fits the preserved memory ceiling");
    for (size_t count : {size_t{0}, size_t{1}, size_t{257}, size_t{300003}}) {
        std::vector<ReplayBatchRecord> expected(count);
        for (size_t i = 0; i < count; ++i)
            workspace.records()[i] = expected[i] = {Hash(i) & ~uint64_t{15}, uint32_t(Hash(i + 71))};
        const auto key = [](const ReplayBatchRecord& record) { return record.hash; };
        std::stable_sort(expected.begin(), expected.end(), [&](const auto& a, const auto& b) {
            return key(a) != key(b) ? key(a) < key(b) : a.file > b.file;
        });
        workspace.Sort(count, key);
        for (size_t i = 0; i < count; ++i)
            Require(workspace.records()[i].hash == expected[i].hash &&
                    workspace.records()[i].file == expected[i].file,
                    "parallel radix differs from full-width stable reference");
    }
    // All aliases share a slot. File order, including ties, must still survive.
    constexpr size_t count = 100003;
    for (size_t i = 0; i < count; ++i) workspace.records()[i] = {i, uint32_t(i % 7)};
    workspace.Sort(count, [](const auto&) { return UINT64_MAX; });
    for (size_t i = 1; i < count; ++i) {
        const auto& a = workspace.records()[i - 1];
        const auto& b = workspace.records()[i];
        Require(a.file > b.file || (a.file == b.file && a.hash < b.hash),
                "same-slot recency or stable ties changed");
    }
}
void CompactAndBudget(ReplayBatchWorkspace& workspace) {
    constexpr uint64_t population = 1310651421;
    constexpr size_t pipeline = 608u << 20;
    Require(ReplayBatchWorkspace::Budget(pipeline, population) ==
            pipeline + (population + 7) / 8, "startup budget differs from pipeline plus one bit per route");
    bool overflow = false;
    try { (void)ReplayBatchWorkspace::Budget(SIZE_MAX, 1); }
    catch (const std::overflow_error&) { overflow = true; }
    Require(overflow, "startup loan arithmetic overflow accepted");
    workspace.Prepare(0, 0, true); // Bounded correctness fixture, not the production loan.
    constexpr size_t count = 300003;
    constexpr uint64_t mask = 15;
    std::vector<uint64_t> expected(count);
    for (size_t i = 0; i < count; ++i)
        workspace.Records<uint64_t>()[i] = expected[i] = (Hash(i) & ~mask) | (i % 16);
    auto slot = [](uint64_t record) { return record >> 23; };
    auto file = [](uint64_t record) { return uint32_t(record & mask); };
    std::stable_sort(expected.begin(), expected.end(), [&](uint64_t a, uint64_t b) {
        return slot(a) != slot(b) ? slot(a) < slot(b) : file(a) > file(b);
    });
    workspace.Sort<uint64_t>(count, slot, file);
    for (size_t i = 0; i < count; ++i)
        Require(workspace.Records<uint64_t>()[i] == expected[i], "compact radix changed stable recency");
    // Merge storage is disjoint from populated records and from other lanes.
    for (size_t lane = 0; lane < ReplayWorkers::kLanes; ++lane)
        std::memset(workspace.merge_buffer(lane), int(lane + 1), workspace.merge_bytes());
    for (size_t i = 0; i < count; ++i)
        Require(workspace.Records<uint64_t>()[i] == expected[i], "merge scratch overlaps sorted records");
}
void InvalidFrames(ReplayBatchWorkspace& workspace, const std::filesystem::path& root) {
    const auto path = root / "witness.trl";
    const std::vector<std::vector<uint8_t>> malformed{{0}, {65}, {64, 1}, {7, 12}};
    for (const auto& payload : malformed) {
        std::vector<uint8_t> compressed(ZSTD_compressBound(payload.size()));
        const auto size = ZSTD_compress(compressed.data(), compressed.size(), payload.data(), payload.size(), 1);
        Require(!ZSTD_isError(size), "fixture compression failed");
        { axiom::storage::ofstream out(path, std::ios::binary);
          out.write(reinterpret_cast<const char*>(compressed.data()), size); }
        bool rejected = false;
        try { workspace.ReadFile(path.string(), size, 10, [](uint64_t, uint32_t) {}); }
        catch (const std::runtime_error&) { rejected = true; }
        Require(rejected, "malformed streamed witness accepted");
    }
}
}

int main() {
    char pattern[] = "/tmp/axiom-replay-batch-XXXXXX";
    const char* root = ::mkdtemp(pattern);
    if (!root) return 1;
    try {
        ReplayWorkers workers;
        Concurrency(workers);
        ReplayBatchWorkspace workspace(workers);
        Sort(workspace);
        InvalidFrames(workspace, root);
        CompactAndBudget(workspace);
        std::filesystem::remove_all(root);
        std::cout << "PASS replay batch: independent workers, drain, stable radix, bounded streaming\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        std::filesystem::remove_all(root);
        return 1;
    }
}
