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
// The fixtures below were written for four lanes; they pass four explicitly.
constexpr size_t kLanes = 4;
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
    for (size_t lane = 0; lane < kLanes; ++lane)
        std::memset(workspace.merge_buffer(lane), int(lane + 1), workspace.merge_bytes());
    for (size_t i = 0; i < count; ++i)
            Require(workspace.Records<uint64_t>()[i] == expected[i], "merge scratch overlaps sorted records");
}
template<class Record>
void GroupedFiles(ReplayBatchWorkspace& workspace) {
    constexpr bool compact = std::is_same_v<Record, uint64_t>;
    workspace.Prepare(0, 0, compact);
    const std::array<uint64_t, 9> sizes{0, 1, 17, 0, 257, 5, 4097, 0, 65537};
    size_t total = 0;
    for (uint64_t size : sizes) total += size;
    struct Window { size_t first; uint64_t offset; size_t count; };
    const std::array<Window, 5> windows{{
        {0, 0, total}, {2, 3, 257}, {4, 10, 4096}, {4, 10, 1}, {sizes.size(), 0, 0}}};
    const auto file_key = [](const Record& value) -> uint32_t {
        if constexpr (compact) return value & 15;
        else return value.file;
    };
    const auto slot_key = [](const Record& value) -> uint64_t {
        if constexpr (compact) return value >> 61;
        else return value.hash >> 61;
    };
    const auto equal = [](const Record& a, const Record& b) {
        if constexpr (compact) return a == b;
        else return a.hash == b.hash && a.file == b.file;
    };
    for (const auto& window : windows) {
        std::vector<Record> expected;
        size_t file = window.first;
        uint64_t offset = window.offset;
        while (expected.size() < window.count) {
            Require(file < sizes.size(), "invalid grouped-file fixture");
            if (offset == sizes[file]) { ++file; offset = 0; continue; }
            const uint64_t hash = Hash(expected.size());
            if constexpr (compact) expected.push_back((hash & ~uint64_t{15}) | file);
            else expected.push_back({hash, static_cast<uint32_t>(file)});
            ++offset;
        }
        std::copy(expected.begin(), expected.end(), workspace.Records<Record>());
        std::stable_sort(expected.begin(), expected.end(), [&](const auto& a, const auto& b) {
            return slot_key(a) != slot_key(b) ? slot_key(a) < slot_key(b) : file_key(a) > file_key(b);
        });
        workspace.SortGroupedFiles<Record>(window.count, slot_key, window.first,
            window.offset, sizes.size(), [&](size_t index) { return sizes[index]; });
        for (size_t i = 0; i < expected.size(); ++i)
            Require(equal(workspace.Records<Record>()[i], expected[i]),
                    "group reversal changed file recency or equal-slot stability");
    }
    const auto first = workspace.Records<Record>()[0];
    bool failed = false;
    try {
        workspace.SortGroupedFiles<Record>(2, slot_key, 0, 0, 1,
            [](size_t) { return uint64_t{1}; });
    } catch (const std::runtime_error&) { failed = true; }
    Require(failed && equal(workspace.Records<Record>()[0], first),
            "invalid group extent published partially reordered records");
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
template<class Record>
void ParallelConstruction(ReplayBatchWorkspace& workspace,
                          const std::array<std::string, kLanes>& paths,
                          const std::array<size_t, kLanes>& sizes, size_t count) {
    constexpr bool compact = std::is_same_v<Record, uint64_t>;
    for (size_t lanes = 1; lanes <= kLanes; ++lanes) {
        // An extra record in each half exercises non-page-aligned scratch.
        const size_t budget = ReplayBatchWorkspace::ParallelInputMemoryBytes(lanes) + 2 * sizeof(Record);
        workspace.Prepare(budget, 0, compact);
        const size_t capacity = workspace.capacity();
        std::atomic<size_t> completed{0};
        const size_t actual = workspace.RunFileReaders([&](size_t, size_t active) {
            Require(active == lanes, "input decoder count is not derived from scratch capacity");
            ++completed;
        });
        Require(actual == lanes && completed == lanes && workspace.capacity() == capacity &&
                workspace.memory_ceiling() == budget, "input readers changed staging capacity or budget");
    }
    Require(count * kLanes <= workspace.capacity(), "parallel input fixture exceeds staging");
    for (unsigned orientation = 0; orientation != 2; ++orientation) {
        auto* records = workspace.Records<Record>();
        std::promise<void> release, entered, independent;
        auto allowed = release.get_future().share();
        auto held = entered.get_future();
        auto progressed = independent.get_future();
        auto run = std::async(std::launch::async, [&] {
            return workspace.RunFileReaders([&](size_t lane, size_t) {
                if (lane == 0) {
                    size_t rejected = 0;
                    const auto rejects = [&](auto&& operation) {
                        try { operation(); } catch (const std::logic_error&) { ++rejected; }
                    };
                    rejects([&] { workspace.Sort<Record>(0, [](const Record&) { return 0u; },
                        [](const Record&) { return 0u; }); });
                    rejects([&] { workspace.SortGroupedFiles<Record>(0, [](const Record&) { return 0u; },
                        0, 0, 0, [](size_t) { return uint64_t{0}; }); });
                    rejects([&] { (void)workspace.merge_buffer(0); });
                    rejects([&] { workspace.Prepare(0, 0, compact); });
                    rejects([&] { workspace.ReadFile(paths[0], sizes[0], 10, [](uint64_t, uint32_t) {}); });
                    Require(rejected == 5, "active input allowed its decoder or scratch to be reused");
                }
                size_t seen = 0;
                workspace.ReadFileOnInputLane(lane, paths[lane], sizes[lane], 10,
                    [&](uint64_t hash, uint32_t bits) {
                        if (lane == 1 && seen == 0) { entered.set_value(); allowed.wait(); }
                        Require(seen < count && bits == 64 && hash == Hash(lane * count + seen),
                                "parallel input changed witness bytes or record order");
                        if constexpr (compact) records[lane * count + seen] = hash;
                        else records[lane * count + seen] = {hash, static_cast<uint32_t>(lane)};
                        if (lane == 3 && seen == 1) independent.set_value();
                        ++seen;
                    });
                Require(seen == count, "parallel input failed to drain a file");
            });
        });
        const bool started = held.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
        const bool advanced = progressed.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
        const bool waiting = run.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready;
        release.set_value();
        Require(run.get() == kLanes && started && advanced && waiting,
                "input readers serialized or escaped their completion barrier");
        for (size_t i = 0; i < count * kLanes; ++i) {
            if constexpr (compact) Require(records[i] == Hash(i), "input scratch overwrote staged records");
            else Require(records[i].hash == Hash(i) && records[i].file == i / count,
                         "input scratch overwrote staged records or file ordinal");
        }
        if constexpr (compact) { records[0] = 1; records[1] = 0; }
        else { records[0] = {1, 0}; records[1] = {0, 0}; }
        workspace.Sort<Record>(2, [](const Record& record) {
            if constexpr (compact) return record;
            else return record.hash;
        }, [](const Record&) { return 0u; });
        Require(workspace.Records<Record>() != records, "fixture did not swap radix halves");
    }
    std::atomic<size_t> drained{0};
    bool failed = false;
    try {
        workspace.RunFileReaders([&](size_t lane, size_t) {
            try {
                workspace.ReadFileOnInputLane(lane, paths[lane], sizes[lane], 10,
                    [&](uint64_t, uint32_t) {
                        if (lane == 1) throw std::runtime_error("injected input failure");
                    });
            } catch (...) { ++drained; throw; }
            ++drained;
        });
    } catch (const std::runtime_error&) { failed = true; }
    Require(failed && drained == kLanes, "input failure released live decoder memory");
    workspace.Sort<Record>(0, [](const Record&) { return 0u; }, [](const Record&) { return 0u; });
    (void)workspace.merge_buffer(0);
}
void ParallelValidation(ReplayWorkers& workers, ReplayBatchWorkspace& workspace,
                        const std::filesystem::path& root) {
    const size_t count = ReplayBatchWorkspace::kInputBytes / sizeof(uint64_t) + 1;
    std::array<std::string, kLanes> paths;
    std::array<size_t, kLanes> sizes{};
    for (size_t lane = 0; lane < kLanes; ++lane) {
        paths[lane] = (root / ("lane-" + std::to_string(lane) + ".trl")).string();
        std::vector<uint8_t> payload(count * 9);
        for (size_t i = 0; i < count; ++i) {
            payload[i * 9] = 64;
            const uint64_t hash = Hash(lane * count + i);
            for (unsigned byte = 0; byte < 8; ++byte)
                payload[i * 9 + 1 + byte] = static_cast<uint8_t>(hash >> (8 * byte));
        }
        std::vector<uint8_t> compressed(ZSTD_compressBound(payload.size()));
        sizes[lane] = ZSTD_compress(compressed.data(), compressed.size(),
            payload.data(), payload.size(), 1);
        Require(!ZSTD_isError(sizes[lane]) &&
                sizes[lane] > ReplayBatchWorkspace::kInputBytes / kLanes,
                "parallel fixture must cross each lane's input and decoder boundaries");
        axiom::storage::ofstream out(paths[lane], std::ios::binary);
        out.write(reinterpret_cast<const char*>(compressed.data()), sizes[lane]);
        Require(bool(out), "cannot write parallel witness fixture");
    }
    for (size_t lanes = 1; lanes <= kLanes; ++lanes) {
        const size_t budget = ReplayBatchWorkspace::ValidationMemoryBytes(lanes);
        workspace.PrepareValidation(budget);
        Require(workspace.validation_lanes() == lanes && workspace.memory_ceiling() == budget,
                "validation decoders exceed the derived startup workspace");
    }
    bool reserved = false;
    try { (void)workspace.records(); }
    catch (const std::logic_error&) { reserved = true; }
    Require(reserved, "staging aliases live validation decoders");
    std::promise<void> release, entered, independent;
    auto allowed = release.get_future().share();
    auto held = entered.get_future();
    auto progressed = independent.get_future();
    std::array<size_t, kLanes> completed{};
    auto run = std::async(std::launch::async, [&] {
        workers.Run([&](size_t lane) {
            size_t seen = 0;
            workspace.ReadFileOnLane(lane, paths[lane], sizes[lane], 10,
                [&](uint64_t hash, uint32_t bits) {
                    if (lane == 1 && seen == 0) { entered.set_value(); allowed.wait(); }
                    Require(bits == 64 && hash == Hash(lane * count + seen),
                            "independent decoder changed witness bytes or record order");
                    if (lane == 3 && seen == 1) independent.set_value();
                    ++seen;
                });
            completed[lane] = seen;
        });
    });
    const bool started = held.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    const bool advanced = progressed.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    const bool waiting = run.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready;
    release.set_value();
    run.get();
    Require(started && advanced && waiting, "independent validation serialized or escaped its barrier");
    for (size_t done : completed) Require(done == count, "validation failed to drain a reader");
    std::atomic<size_t> drained{0};
    bool failed = false;
    try {
        workers.Run([&](size_t lane) {
            try {
                workspace.ReadFileOnLane(lane, paths[lane], sizes[lane], 10,
                    [&](uint64_t, uint32_t) {
                        if (lane == 1) throw std::runtime_error("injected validation failure");
                    });
            } catch (...) { ++drained; throw; }
            ++drained;
        });
    } catch (const std::runtime_error&) { failed = true; }
    Require(failed && drained == kLanes, "validation error outlived a reader");
    ParallelConstruction<uint64_t>(workspace, paths, sizes, count);
    ParallelConstruction<ReplayBatchRecord>(workspace, paths, sizes, count);
    workspace.Prepare(0, 0, false);
    Sort(workspace); // Readers have drained before their memory becomes staging.
}
}

int main() {
    char pattern[] = "/tmp/axiom-replay-batch-XXXXXX";
    const char* root = ::mkdtemp(pattern);
    if (!root) return 1;
    try {
        ReplayWorkers workers(kLanes);
        Concurrency(workers);
        ReplayBatchWorkspace workspace(workers);
        Sort(workspace);
        InvalidFrames(workspace, root);
        CompactAndBudget(workspace);
        GroupedFiles<ReplayBatchRecord>(workspace);
        GroupedFiles<uint64_t>(workspace);
        ParallelValidation(workers, workspace, root);
        // Uneven lane counts: aligned parallel read spans and sort splits.
        ReplayWorkers seven(7);
        Require(seven.lanes() == 7 && ReplayWorkers(ReplayWorkers::DefaultLanes()).lanes() ==
                std::max<size_t>(1, std::thread::hardware_concurrency()),
                "replay lane count");
        ReplayBatchWorkspace uneven(seven);
        Sort(uneven);
        GroupedFiles<ReplayBatchRecord>(uneven);
        GroupedFiles<uint64_t>(uneven);
        std::filesystem::remove_all(root);
        std::cout << "PASS replay batch: independent workers, drain, stable radix, bounded streaming\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        std::filesystem::remove_all(root);
        return 1;
    }
}
