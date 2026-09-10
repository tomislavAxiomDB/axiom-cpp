#include "streaming_route_batch_reader.h"
#include "streaming_route_journal.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>
#include <unistd.h>

using Journal = axiom::detail::StreamingRouteJournal;
using axiom::detail::ReadStreamingRouteBatch;
using axiom::detail::StreamingRouteBatchBlock;
using axiom::detail::StreamingRouteBatchReadStats;

static void Require(bool value, const char* reason) {
    if (!value) throw std::runtime_error(reason);
}

static void CheckPlan() {
    using axiom::detail::PlanStreamingRouteBatchRead;
    static_assert(Journal::kBlockBytes == axiom::detail::kStreamingRouteReadBlockBytes);
    constexpr uint64_t two = Journal::kBlockBytes + 3u * 4096u;
    constexpr uint64_t four = 3u * Journal::kBlockBytes + 5u * 4096u;
    Require(PlanStreamingRouteBatchRead(8, two - 1u, true).lanes == 1 &&
            PlanStreamingRouteBatchRead(8, two, true).lanes == 2 &&
            PlanStreamingRouteBatchRead(8, four - 1u, true).lanes == 2 &&
            PlanStreamingRouteBatchRead(8, four, true).lanes == 4,
            "reader crossed exact reserved-scratch threshold");
    Require(PlanStreamingRouteBatchRead(SIZE_MAX, UINT64_MAX, true).lanes == 4 &&
            PlanStreamingRouteBatchRead(3, UINT64_MAX, true).lanes == 2 &&
            PlanStreamingRouteBatchRead(1, UINT64_MAX, true).lanes == 1 &&
            PlanStreamingRouteBatchRead(0, UINT64_MAX, true).lanes == 1 &&
            PlanStreamingRouteBatchRead(8, UINT64_MAX, false).lanes == 1,
            "reader ignored lane/block/disabled bound");
    Require(PlanStreamingRouteBatchRead(8, four, true).scratch_bytes == four &&
            PlanStreamingRouteBatchRead(1, 0, true).scratch_bytes == 0,
            "reader charged borrowed journal storage twice");
    // Four already-admitted mask=1 mutation lanes fund four reads, despite
    // one radix workspace alone being smaller than one extra read block.
    constexpr uint64_t radix = 55128;
    constexpr uint64_t admitted = radix + 3u * (radix + 192u) + 5u * 4096u;
    Require(PlanStreamingRouteBatchRead(20, admitted, true).lanes == 4 &&
            admitted >= four, "existing four-lane reservation cannot fund load");
}

static uint64_t Hash(size_t record) {
    return UINT64_C(0xab12000000000000) ^ (record * UINT64_C(0x9e3779b97f4a7c15));
}
static uint8_t Mask(size_t record, size_t byte) {
    return static_cast<uint8_t>(record * 31u + byte * 73u + (record >> 9u));
}
static void Append(Journal& journal, size_t records, size_t width) {
    for (size_t i = 0; i < records; ++i) {
        const size_t producer = (i / journal.block_records()) % 2u;
        auto* mask = journal.Append(Hash(i), 1u + i % 13u, producer);
        for (size_t byte = 0; byte < width; ++byte) mask[byte] = Mask(i, byte);
    }
}
static StreamingRouteBatchBlock View(const Journal::PublishedBatchBlock& block) {
    return {block.records, block.count, block.ahead_of_global_minimum,
            block.physical_read_bytes};
}

static void CheckJournalRoundTrip(const std::string& directory, size_t width,
                                  bool parallel, bool ram_tail) {
    const std::string name = directory + "/round-" + std::to_string(width) +
        (parallel ? "-parallel" : "-serial") + (ram_tail ? "-ram" : "-disk");
    axiom::CompactionRoutePipeline pipeline(4);
    Journal journal(name, width, &pipeline, false, 3);
    const size_t full = journal.block_records();
    const size_t records = full * 8u + 7u;
    Append(journal, records, width);
    if (ram_tail) journal.Finish();
    else journal.Seal();
    auto frontier = [](size_t producer) { return producer == 2 ? 0u : 13u; };
    auto blocked = [](size_t producer) { return producer == 0 ? 13u : 0u; };
    Require(!journal.BeginPublishedBatch(records, 3, blocked),
            "head-ready/tail-unpublished batch became readable");
    std::vector<uint64_t> hashes(records + 2u, UINT64_MAX);
    std::vector<uint8_t> masks(records * width + 2u, 0xed);
    size_t dispatches = 0;
    // Consume a nonzero cursor first, then include the last partial disk/RAM
    // block in a second batch; absolute journal ordinals must not be rebased.
    size_t done = 0;
    for (size_t take : {full * 3u, records - full * 3u}) {
        const auto extent = journal.BeginPublishedBatch(take, 3, frontier);
        Require(extent.has_value(), "fully published batch unavailable");
        StreamingRouteBatchReadStats result;
        const auto task = pipeline.CreateBatch();
        pipeline.Submit(task, [&] {
            result = ReadStreamingRouteBatch(
                take, full, width, UINT64_C(241568), parallel,
                journal.BatchReadBuffer(), hashes.data() + 1u + done,
                masks.data() + 1u + done * width,
                [&](size_t block, uint8_t* buffer) {
                    return View(journal.ReadPublishedBatchBlock(
                        *extent, block, buffer, 3, frontier));
                },
                [&](size_t lanes, const auto& child) {
                    ++dispatches;
                    pipeline.RunCooperatively(lanes, child);
                }, true);
            journal.CommitPublishedBatch(*extent);
        });
        pipeline.Wait(task);
        const size_t blocks = 1u + (take - 1u) / full;
        const bool includes_tail = done + take == records;
        Require(result.records == take && result.blocks == blocks &&
                result.early_records == take && result.early_blocks == blocks &&
                result.physical_read_bytes ==
                    (blocks - (ram_tail && includes_tail)) * Journal::kBlockBytes &&
                result.lanes == (parallel ? (blocks < 4 ? 2u : 4u) : 1u) &&
                result.scratch_bytes <= 241568 && result.load_elapsed_ns > 0,
                "read batch counts, funded width, or physical/RAM stats differ");
        bool twice = false;
        try { journal.CommitPublishedBatch(*extent); }
        catch (const std::logic_error&) { twice = true; }
        Require(twice, "batch cursor committed twice");
        done += take;
        Require(journal.readable_records() == records - done,
                "whole-batch cursor lost or repeated records");
    }
    Require(done == records && journal.pending_records() == 0 &&
            dispatches == (parallel ? 2u : 0u), "serial fallback dispatched children");
    for (size_t i = 0; i < records; ++i) {
        Require(hashes[i + 1u] == Hash(i), "parallel reader changed hash ordering");
        for (size_t byte = 0; byte < width; ++byte)
            Require(masks[1u + i * width + byte] == Mask(i, byte),
                    "parallel reader lost a provenance byte");
    }
    Require(hashes.front() == UINT64_MAX && hashes.back() == UINT64_MAX &&
            masks.front() == 0xed && masks.back() == 0xed,
            "parallel reader wrote beyond destination spans");
}

static void CheckExceptionJoinAndRetry(const std::string& directory) {
    axiom::CompactionRoutePipeline pipeline(4);
    Journal journal(directory + "/join-retry", 2, &pipeline, false, 3);
    const size_t full = journal.block_records();
    const size_t records = full * 3u + 11u;
    Append(journal, records, 2);
    journal.Finish();
    auto frontier = [](size_t producer) { return producer == 2 ? 0u : 13u; };
    const auto extent = journal.BeginPublishedBatch(records, 3, frontier);
    Require(extent.has_value(), "retry fixture not ready");
    std::vector<uint64_t> hashes(records);
    std::vector<uint8_t> masks(records * 2u);
    std::mutex mutex;
    std::condition_variable changed;
    size_t entered = 0;
    bool release = false;
    std::atomic<bool> returned{false};
    std::atomic<bool> failed{false};
    const auto task = pipeline.CreateBatch();
    pipeline.Submit(task, [&] {
        try {
            ReadStreamingRouteBatch(
                records, full, 2, 241568, true, journal.BatchReadBuffer(),
                hashes.data(), masks.data(),
                [&](size_t block, uint8_t* buffer) {
                    {
                        std::unique_lock<std::mutex> lock(mutex);
                        ++entered;
                        changed.notify_all();
                        if (block != 0)
                            changed.wait(lock, [&] { return release; });
                    }
                    if (block == 0) throw std::runtime_error("injected read failure");
                    return View(journal.ReadPublishedBatchBlock(
                        *extent, block, buffer, 3, frontier));
                }, [&](size_t lanes, const auto& child) {
                    pipeline.RunCooperatively(lanes, child);
                });
        } catch (const std::runtime_error&) { failed.store(true); }
        returned.store(true);
    });
    bool all_entered, returned_early;
    {
        std::unique_lock<std::mutex> lock(mutex);
        all_entered = changed.wait_for(lock, std::chrono::seconds(5),
                                      [&] { return entered == 4; });
        returned_early = returned.load();
        release = true;
        changed.notify_all();
    }
    pipeline.Wait(task);
    Require(all_entered && !returned_early && failed.load() && returned.load(),
            "read failure did not join every active child before returning");
    Require(journal.readable_records() == records,
            "failed read consumed an unpublished partial destination");

    // Rechecking each block catches an invalid/regressed frontier even after
    // admission. Malformed counts also fail before consuming the cursor.
    for (bool bad_frontier : {true, false}) {
        const auto attempt = pipeline.CreateBatch();
        bool rejected = false;
        pipeline.Submit(attempt, [&] {
            try {
                ReadStreamingRouteBatch(
                    records, full, 2, 241568, true, journal.BatchReadBuffer(),
                    hashes.data(), masks.data(),
                    [&](size_t block, uint8_t* buffer) {
                        auto invalid = [](size_t) { return uint64_t{0}; };
                        auto input = bad_frontier
                            ? journal.ReadPublishedBatchBlock(*extent, block, buffer, 3, invalid)
                            : journal.ReadPublishedBatchBlock(*extent, block, buffer, 3, frontier);
                        if (!bad_frontier && block == 1) --input.count;
                        return View(input);
                    }, [&](size_t lanes, const auto& child) {
                        pipeline.RunCooperatively(lanes, child);
                    });
            } catch (const std::logic_error&) { rejected = true; }
        });
        pipeline.Wait(attempt);
        Require(rejected && journal.readable_records() == records,
                "invalid frontier/header consumed the batch");
    }
    const auto retry = pipeline.CreateBatch();
    pipeline.Submit(retry, [&] {
        const auto result = ReadStreamingRouteBatch(
            records, full, 2, 241568, true, journal.BatchReadBuffer(),
            hashes.data(), masks.data(),
            [&](size_t block, uint8_t* buffer) {
                return View(journal.ReadPublishedBatchBlock(
                    *extent, block, buffer, 3, frontier));
            }, [&](size_t lanes, const auto& child) {
                pipeline.RunCooperatively(lanes, child);
            });
        Require(result.records == records, "failed-read retry lost records");
        journal.CommitPublishedBatch(*extent);
    });
    pipeline.Wait(retry);
    Require(journal.pending_records() == 0, "successful retry left journal records");
    for (size_t i = 0; i < records; ++i)
        Require(hashes[i] == Hash(i) && masks[2u * i] == Mask(i, 0) &&
                masks[2u * i + 1u] == Mask(i, 1), "retry corrupted destination");
}

int main() {
    char pattern[] = "/tmp/axiom-route-batch-reader.XXXXXX";
    const char* path = ::mkdtemp(pattern);
    if (path == nullptr) return 1;
    const std::filesystem::path directory(path);
    try {
        CheckPlan();
        for (size_t width : {size_t{1}, size_t{2}, size_t{9}, size_t{16}})
            for (bool parallel : {false, true})
                for (bool ram_tail : {false, true})
                    CheckJournalRoundTrip(directory.string(), width, parallel, ram_tail);
        CheckExceptionJoinAndRetry(directory.string());
        std::filesystem::remove_all(directory);
        std::cout << "streaming route batch reader checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        std::filesystem::remove_all(directory);
        return 1;
    }
}
