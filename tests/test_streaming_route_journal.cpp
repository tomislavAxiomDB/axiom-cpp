#include "streaming_route_journal.h"
#include "streaming_route_admission.h"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <mutex>
#include <vector>
#include <unistd.h>

static void Require(bool condition, const char* what) {
    if (!condition) throw std::runtime_error(what);
}

static void CheckReadyFirstTraversal() {
    for (const size_t domains : {size_t{1}, size_t{2}, size_t{64}, size_t{256}}) {
        for (size_t producer : {size_t{0}, size_t{1}, size_t{127}}) {
            std::array<unsigned, 256> attempts{}, completed{};
            size_t ready_completed = 0;
            const size_t blocked = (producer * 17u) & (domains - 1u);
            axiom::detail::VisitStreamingDomainsReadyFirst(domains, producer,
                [&](size_t domain, bool blocking) {
                    Require(domain < domains, "traversal exceeded domain count");
                    ++attempts[domain];
                    if (!blocking && domain == blocked) return false;
                    if (blocking) {
                        Require(domain == blocked && ready_completed == domains - 1u,
                                "busy domain blocked unrelated ready work");
                    } else {
                        ++ready_completed;
                    }
                    ++completed[domain];
                    return true;
                });
            for (size_t domain = 0; domain < domains; ++domain) {
                Require(completed[domain] == 1 &&
                            attempts[domain] == (domain == blocked ? 2u : 1u),
                        "ready-first traversal repeated or lost an append");
            }
            size_t tries = 0, waits = 0;
            axiom::detail::VisitStreamingDomainsReadyFirst(domains, producer,
                [&](size_t, bool blocking) {
                    if (!blocking) { ++tries; return false; }
                    Require(tries == domains, "all-busy path skipped ready search");
                    ++waits;
                    return true;
                });
            Require(tries == domains && waits == domains,
                    "all-busy traversal spun or failed to complete");
        }
    }
}

static void CheckBulkAppend(const std::string& directory) {
    using Journal = axiom::detail::StreamingRouteJournal;
    constexpr size_t producers = 128;
    for (size_t width : {size_t{1}, size_t{2}, size_t{9}, size_t{16}}) {
        Journal scalar(directory + "/scalar-" + std::to_string(width) + ".route",
                       width, nullptr, false, producers);
        Journal bulk(directory + "/bulk-" + std::to_string(width) + ".route",
                     width, nullptr, false, producers);
        const size_t full = scalar.block_records();
        size_t total = 0;
        // Cross physical block boundaries inside a bulk call and switch
        // contributors between calls. Pages intentionally arrive unordered.
        const std::array<size_t, 5> batches{0, full - 3u, full + 19u, 1u, full / 2u};
        for (size_t batch = 0; batch < batches.size(); ++batch) {
            const size_t producer = (batch * 43u) % producers;
            const size_t count = batches[batch];
            std::vector<uint8_t> records(count * (16u + width));
            for (size_t i = 0; i < count; ++i) {
                const uint64_t hash = UINT64_C(0xb017000000000000) + total + i;
                const uint64_t page = 1u + ((i * 97u + batch * 997u) % 10000u);
                auto* record = records.data() + i * (16u + width);
                std::memcpy(record, &hash, 8);
                std::memcpy(record + 8, &page, 8);
                auto* mask = scalar.Append(hash, page, producer);
                for (size_t byte = 0; byte < width; ++byte)
                    mask[byte] = record[16u + byte] =
                        static_cast<uint8_t>((total + i) * 31u + byte * 13u);
            }
            bulk.AppendProducerRecords(records.data(), count, producer);
            total += count;
            Require(scalar.written_bytes() == bulk.written_bytes() &&
                        scalar.readable_records() == bulk.readable_records() &&
                        scalar.pending_records() == bulk.pending_records(),
                    "bulk append changed block publication/accounting");
        }
        scalar.Seal();
        bulk.Seal();
        size_t seen = 0;
        while (seen < total) {
            const uint8_t *a = nullptr, *b = nullptr;
            size_t na = 0, nb = 0;
            // Each contributor must impose exactly the scalar implementation's
            // requirement, including requirements inherited from older blocks.
            for (size_t stopped = 0; stopped < producers; ++stopped) {
                for (uint64_t page : {uint64_t{0}, uint64_t{5000}, uint64_t{9999},
                                      uint64_t{10000}}) {
                    auto frontier = [&](size_t producer) {
                        return producer == stopped ? page : UINT64_MAX;
                    };
                    Require(scalar.PeekPublished(producers, frontier, &a, &na) ==
                                bulk.PeekPublished(producers, frontier, &b, &nb),
                            "bulk append changed cumulative producer requirements");
                }
            }
            auto all = [](size_t) { return UINT64_MAX; };
            Require(scalar.PeekPublished(producers, all, &a, &na) &&
                        bulk.PeekPublished(producers, all, &b, &nb) && na == nb &&
                        std::memcmp(a, b, na * (8u + width)) == 0,
                    "bulk append changed records/provenance or block boundaries");
            seen += na;
            scalar.Consume();
            bulk.Consume();
        }
        Require(seen == total && bulk.pending_records() == 0,
                "bulk append lost or duplicated records");
        bool rejected = false;
        try { bulk.AppendProducerRecords(nullptr, 1, 0); }
        catch (const std::invalid_argument&) { rejected = true; }
        Require(rejected, "bulk append accepted missing source records");
        rejected = false;
        try { bulk.AppendProducerRecords(nullptr, 0, producers); }
        catch (const std::invalid_argument&) { rejected = true; }
        Require(rejected, "bulk append accepted invalid producer");
        // A bulk append following a manually sealed partial block must not
        // re-enable indexed full-batch reads of a non-packed journal.
        std::vector<uint8_t> one(16u + width, 0);
        bulk.AppendProducerRecords(one.data(), 1, 0);
        bulk.Seal();
        rejected = false;
        try { (void)bulk.BatchPublished(1, producers, [](size_t) { return UINT64_MAX; }); }
        catch (const std::logic_error&) { rejected = true; }
        Require(rejected, "bulk append forgot manually sealed partial prefix");
    }
}

static void Check128ProducerBatch(const std::string& directory) {
    using Journal = axiom::detail::StreamingRouteJournal;
    constexpr size_t producers = 128;
    constexpr size_t mask_bytes = 16;
    constexpr size_t tail = 13;
    static_assert(sizeof(Journal::Header) + producers * sizeof(uint64_t) <= 4096,
                  "128 producer requirements must fit the one-page probe");
    static_assert(Journal::kResidentBytes == 128u * 1024u,
                  "logical producer count must not enlarge resident buffers");
    axiom::CompactionRoutePipeline pipeline(2);
    {
        Journal journal(directory + "/128-producer-bottom-epoch-stream.route",
                        mask_bytes, &pipeline, false, producers);
        const size_t full = journal.block_records();
        Require(full == (Journal::kBlockBytes - sizeof(Journal::Header) -
                         producers * sizeof(uint64_t)) / (8u + mask_bytes),
                "128 producer requirements changed record accounting");
        Require(full >= 64, "fixture must include every producer");
        const size_t total = 2 * full + tail;
        auto producer_for = [&](size_t record) {
            return record < full ? record % 64u :
                (record < 2 * full ? 64u + (record - full) % 64u : 127u);
        };
        for (size_t i = 0; i < total; ++i) {
            const size_t producer = producer_for(i);
            const uint64_t page = i < full ? 100u + producer :
                (i < 2 * full ? 300u + producer : 1000u + i - 2 * full);
            auto* mask = journal.Append(UINT64_C(0xc128000000000000) + i,
                                         page, producer);
            for (size_t byte = 0; byte < mask_bytes; ++byte)
                mask[byte] = static_cast<uint8_t>(i * 7u + byte * 31u);
        }
        journal.Seal();
        std::array<std::atomic<uint64_t>, producers> pages{};
        for (size_t producer = 0; producer < 64; ++producer)
            pages[producer].store(100u + producer, std::memory_order_release);
        auto frontier = [&](size_t producer) {
            return pages[producer].load(std::memory_order_acquire);
        };
        // Producers 64..127 are queued with zero frontiers. They have no
        // requirements in the first block and must not stall that prefix.
        Require(journal.BatchPublished(full, producers, frontier),
                "inactive queued producers blocked the independent head");
        Require(pipeline.GetStats().scratch_read_bytes == 4096u,
                "128-producer header probe exceeded one aligned page");
        size_t seen = 0;
        std::array<bool, producers> visited{};
        auto consume = [&](size_t expected) {
            const uint8_t* records = nullptr;
            size_t count = 0;
            Require(journal.PeekPublished(producers, frontier, &records, &count) &&
                        count == expected,
                    "128-producer admitted data did not become readable");
            for (size_t i = 0; i < count; ++i, ++seen) {
                const uint8_t* record = records + i * (8u + mask_bytes);
                uint64_t hash;
                std::memcpy(&hash, record, sizeof(hash));
                Require(hash == UINT64_C(0xc128000000000000) + seen,
                        "128-producer record order/conservation failed");
                for (size_t byte = 0; byte < mask_bytes; ++byte)
                    Require(record[8u + byte] ==
                                static_cast<uint8_t>(seen * 7u + byte * 31u),
                            "128-producer probe changed wide provenance");
                visited[producer_for(seen)] = true;
            }
            journal.Consume();
        };
        consume(full);
        // The final header must summarize the entire remaining coalesced
        // batch, including the full middle block and producer 127's new tail.
        Require(!journal.BatchPublished(full + tail, producers, frontier),
                "queued contributing producers exposed the later batch");
        for (size_t producer = 64; producer < producers; ++producer)
            pages[producer].store(300u + producer, std::memory_order_release);
        Require(!journal.BatchPublished(full + tail, producers, frontier),
                "producer 127's later tail requirement was omitted");
        const uint64_t cached_bytes = pipeline.GetStats().scratch_read_bytes;
        Require(cached_bytes == Journal::kBlockBytes + 2u * 4096u,
                "later 128-producer batch header used extra I/O");
        pages[127].store(UINT64_MAX, std::memory_order_release);
        pages[126].store(425, std::memory_order_release);  // needs 426
        Require(!journal.BatchPublished(full + tail, producers, frontier),
                "producer completion bypassed another contributor");
        pages[126].store(426, std::memory_order_release);
        // Deliberate regression only in the fixture: the consumed first
        // block must still be represented in the cumulative final header.
        pages[0].store(99, std::memory_order_release);
        Require(!journal.BatchPublished(full + tail, producers, frontier),
                "128-producer cumulative prefix lost the consumed head");
        pages[0].store(UINT64_MAX, std::memory_order_release);
        Require(journal.BatchPublished(full + tail, producers, frontier) &&
                    pipeline.GetStats().scratch_read_bytes == cached_bytes,
                "128-producer completion failed or reread cached requirements");
        consume(full);
        consume(tail);
        Require(seen == total && journal.pending_records() == 0 &&
                    std::all_of(visited.begin(), visited.end(), [](bool v) { return v; }),
                "not all 128 distinct producer IDs survived the batch");
        Require(pipeline.GetStats().scratch_read_bytes ==
                    3u * Journal::kBlockBytes + 2u * 4096u &&
                    pipeline.GetStats().scratch_write_bytes == 3u * Journal::kBlockBytes,
                "128-producer aligned probe/data accounting failed");
        bool rejected = false;
        try { (void)journal.Append(0, 0, producers); }
        catch (const std::invalid_argument&) { rejected = true; }
        Require(rejected && journal.pending_records() == 0,
                "producer ID 128 was accepted by a 128-producer journal");
    }
    Require(pipeline.GetStats().scratch_live_bytes == 0,
            "128-producer journal scratch did not release");
}

static void CheckTerminalRamHandoff(const std::string& directory) {
    using Journal = axiom::detail::StreamingRouteJournal;
    constexpr size_t producers = 128;
    axiom::CompactionRoutePipeline pipeline(1);
    static_assert(Journal::kResidentBytes == 2u * Journal::kBlockBytes,
                  "terminal handoff must retain the existing two buffers");
    for (const size_t width : {size_t{1}, size_t{2}, size_t{9}}) {
        const size_t capacity = (Journal::kBlockBytes - sizeof(Journal::Header) -
                                 producers * sizeof(uint64_t)) / (8u + width);
        for (const size_t records : {size_t{0}, size_t{1}, capacity - 1u,
                                    capacity, capacity + 17u, 2u * capacity,
                                    2u * capacity + 13u}) {
            const auto before = pipeline.GetStats();
            const std::string stem = directory + "/terminal-" +
                std::to_string(width) + "-" + std::to_string(records);
            {
                Journal scalar(stem + "-disk.route", width, nullptr, false, producers);
                Journal journal(stem + "-ram.route", width, &pipeline, false, producers);
                std::array<uint64_t, producers> requirements{};
                for (size_t i = 0; i < records; ++i) {
                    const uint64_t hash = UINT64_C(0x17b4000000000000) + i;
                    const size_t producer = i % producers;
                    const uint64_t page = 1u + (i * 97u) % 10007u;
                    requirements[producer] = std::max(requirements[producer], page);
                    uint8_t* a = scalar.Append(hash, page, producer);
                    uint8_t* b = journal.Append(hash, page, producer);
                    for (size_t byte = 0; byte < width; ++byte)
                        a[byte] = b[byte] = static_cast<uint8_t>(i * 31u + byte);
                }
                scalar.Seal();
                journal.Finish();
                journal.Finish();
                const uint64_t physical = records == 0 ? 0 :
                    ((records - 1u) / capacity) * Journal::kBlockBytes;
                const uint64_t logical = records == 0 ? 0 :
                    ((records + capacity - 1u) / capacity) * Journal::kBlockBytes;
                Require(journal.written_bytes() == logical &&
                            journal.physical_written_bytes() == physical &&
                            journal.readable_records() == records &&
                            journal.pending_records() == records,
                        "terminal handoff changed logical/physical publication");
                Require(pipeline.GetStats().scratch_write_bytes - before.scratch_write_bytes == physical &&
                            pipeline.GetStats().scratch_live_bytes == physical,
                        "terminal RAM block charged physical disk storage");
                if (records != 0) {
                    auto all = [](size_t) { return UINT64_MAX; };
                    Require(journal.BatchPublished(records, producers, all),
                            "terminal RAM batch was not published");
                    for (size_t blocked = 0; blocked < producers; ++blocked) {
                        auto frontier = [&](size_t producer) {
                            return producer == blocked && requirements[producer] != 0
                                ? requirements[producer] - 1u : UINT64_MAX;
                        };
                        Require(journal.BatchPublished(records, producers, frontier) ==
                                    scalar.BatchPublished(records, producers, frontier),
                                "RAM tail changed exact cumulative producer frontier");
                    }
                    Require(pipeline.GetStats().scratch_read_bytes == before.scratch_read_bytes,
                            "RAM tail header probe performed physical I/O");
                }
                size_t seen = 0;
                const uint8_t *a = nullptr, *b = nullptr;
                size_t na = 0, nb = 0;
                auto all = [](size_t) { return UINT64_MAX; };
                while (journal.PeekPublished(producers, all, &b, &nb)) {
                    Require(scalar.PeekPublished(producers, all, &a, &na) &&
                                na == nb && std::memcmp(a, b, na * (8u + width)) == 0,
                            "terminal RAM handoff changed FIFO/provenance");
                    seen += nb;
                    scalar.Consume();
                    journal.Consume();
                }
                Require(seen == records && journal.pending_records() == 0 &&
                            !scalar.PeekPublished(producers, all, &a, &na) &&
                            pipeline.GetStats().scratch_read_bytes - before.scratch_read_bytes == physical,
                        "terminal handoff lost records or charged RAM reads");
                bool rejected = false;
                try { (void)journal.Append(1, 1); }
                catch (const std::logic_error&) { rejected = true; }
                Require(rejected, "append after Finish changed immutable tail");
                rejected = false;
                try { journal.AppendProducerRecords(nullptr, 0, 0); }
                catch (const std::logic_error&) { rejected = true; }
                Require(rejected, "bulk append after Finish was allowed");
                rejected = false;
                try { journal.Seal(); }
                catch (const std::logic_error&) { rejected = true; }
                Require(rejected, "Seal after Finish was allowed");
            }
            Require(pipeline.GetStats().scratch_live_bytes == 0,
                    "terminal journal unlink released logical instead of physical bytes");
        }
    }
    // Existing callers can still Seal a partial block and then finish an
    // empty tail. That already-persisted block must not be charged or published
    // again, nor confused with the terminal RAM optimization.
    {
        Journal journal(directory + "/terminal-already-sealed.route", 1, nullptr, false, 1);
        *journal.Append(7, 3) = 1;
        journal.Seal();
        journal.Finish();
        Require(journal.written_bytes() == Journal::kBlockBytes &&
                    journal.physical_written_bytes() == Journal::kBlockBytes,
                "Finish duplicated an already sealed terminal block");
        const uint8_t* records = nullptr;
        size_t count = 0;
        Require(journal.Peek(3, &records, &count) && count == 1 && records[8] == 1,
                "legacy Seal changed under terminal Finish");
        journal.Consume();
    }
}

static void CheckPublishedBatchReadFailures(const std::string& directory) {
    using Journal = axiom::detail::StreamingRouteJournal;
    constexpr size_t producers = 128;
    const std::string path = directory + "/batch-read-validation.route";
    Journal journal(path, 2, nullptr, false, producers);
    const size_t count = journal.block_records() * 2u + 7u;
    for (size_t i = 0; i < count; ++i) {
        auto* mask = journal.Append(i, i + 1u, i % producers);
        mask[0] = static_cast<uint8_t>(i);
        mask[1] = static_cast<uint8_t>(i >> 8u);
    }
    auto all = [](size_t) { return UINT64_MAX; };
    Require(!journal.BeginPublishedBatch(count, producers, all),
            "batch reader admitted an unsealed terminal record");
    journal.Finish();
    auto extent = journal.BeginPublishedBatch(count, producers, all);
    Require(extent && extent->block_count == 3 && extent->records == count &&
                extent->first_offset == 0 && extent->first_record == 0,
            "published batch extent changed exact cursor/capacity");
    auto reject = [&](auto&& action, const char* message) {
        bool rejected = false;
        try { action(); }
        catch (const std::exception&) { rejected = true; }
        Require(rejected && journal.pending_records() == count &&
                    journal.readable_records() == count, message);
    };
    reject([&] {
        (void)journal.ReadPublishedBatchBlock(*extent, 3, journal.BatchReadBuffer(),
                                              producers, all);
    }, "out-of-range batch block was accepted or advanced cursor");
    reject([&] {
        (void)journal.ReadPublishedBatchBlock(*extent, 0, journal.BatchReadBuffer() + 1,
                                              producers, all);
    }, "unaligned batch scratch was accepted or advanced cursor");
    reject([&] {
        (void)journal.ReadPublishedBatchBlock(*extent, 0, journal.BatchReadBuffer(),
                                              producers, [](size_t) { return uint64_t{0}; });
    }, "batch reader skipped its exact producer frontier checks");
    reject([&] {
        auto edited = *extent;
        --edited.records; // Same block count, but not the captured extent.
        journal.CommitPublishedBatch(edited);
    }, "edited batch extent committed a different record count");

    const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    Require(fd >= 0, "cannot open batch validation fixture");
    Journal::Header saved;
    Require(::pread(fd, &saved, sizeof(saved), 0) == static_cast<ssize_t>(sizeof(saved)),
            "cannot read batch validation header");
    for (size_t field = 0; field < 3; ++field) {
        auto malformed = saved;
        if (field == 0) ++malformed.magic;
        else if (field == 1) ++malformed.ordinal;
        else --malformed.count;
        Require(::pwrite(fd, &malformed, sizeof(malformed), 0) ==
                    static_cast<ssize_t>(sizeof(malformed)), "cannot corrupt fixture header");
        reject([&] {
            (void)journal.ReadPublishedBatchBlock(*extent, 0, journal.BatchReadBuffer(),
                                                  producers, all);
        }, "malformed block bypassed validation or advanced cursor");
        Require(::pwrite(fd, &saved, sizeof(saved), 0) == static_cast<ssize_t>(sizeof(saved)),
                "cannot restore fixture header");
    }
    ::close(fd);
    // A failed helper may have overwritten the old cached-header storage.
    // A fresh Begin invalidates the old extent and can retry the same cursor.
    const auto old_extent = *extent;
    extent = journal.BeginPublishedBatch(count, producers, all);
    Require(extent.has_value(), "failed batch could not retry its unchanged cursor");
    reject([&] { journal.CommitPublishedBatch(old_extent); },
           "old batch generation committed after retry");
    size_t seen = 0;
    uint64_t physical = 0;
    for (size_t block = 0; block < extent->block_count; ++block) {
        const auto view = journal.ReadPublishedBatchBlock(
            *extent, block, journal.BatchReadBuffer(), producers, all);
        for (size_t i = 0; i < view.count; ++i) {
            uint64_t hash;
            std::memcpy(&hash, view.records + i * 10u, 8);
            Require(hash == seen + i, "batch block retry changed FIFO records");
        }
        seen += view.count;
        physical += view.physical_read_bytes;
    }
    Require(seen == count && physical == 2u * Journal::kBlockBytes,
            "parallel block API misreported disk prefix or RAM tail");
    journal.CommitPublishedBatch(*extent);
    Require(journal.pending_records() == 0 && journal.readable_records() == 0,
            "batch commit did not consume its complete extent");
    bool rejected = false;
    try { journal.CommitPublishedBatch(*extent); }
    catch (const std::logic_error&) { rejected = true; }
    Require(rejected, "published batch was committed twice");

    // A valid final RAM header cannot hide a truncated earlier disk block.
    const std::string truncated_path = directory + "/batch-read-truncated.route";
    Journal truncated(truncated_path, 2, nullptr, false, 1);
    const size_t truncated_count = truncated.block_records() + 1u;
    for (size_t i = 0; i < truncated_count; ++i)
        *truncated.Append(i, i + 1u) = 1;
    truncated.Finish();
    const auto truncated_extent = truncated.BeginPublishedBatch(truncated_count, 1, all);
    Require(truncated_extent.has_value() && ::truncate(truncated_path.c_str(), 4096) == 0,
            "cannot truncate batch validation fixture");
    rejected = false;
    try {
        (void)truncated.ReadPublishedBatchBlock(
            *truncated_extent, 0, truncated.BatchReadBuffer(), 1, all);
    } catch (const std::logic_error&) { rejected = true; }
    Require(rejected && truncated.pending_records() == truncated_count,
            "truncated batch block advanced the read cursor");
}

static void CheckPartialBatchBeforeFinish(const std::string& directory) {
    using Journal = axiom::detail::StreamingRouteJournal;
    using axiom::detail::PlanStreamingRouteBatchRecords;
    constexpr size_t producers = 3;
    constexpr size_t width = 9;
    axiom::CompactionRoutePipeline pipeline(1);
    {
        Journal journal(directory + "/partial-before-finish.route",
                        width, &pipeline, false, producers);
        const size_t full = journal.block_records();
        const size_t target = 4u * full;
        const size_t half = 2u * full;
        size_t appended = 0;
        auto append_until = [&](size_t end) {
            for (; appended < end; ++appended) {
                const size_t producer = appended % 2u;
                const uint64_t page = appended < half
                    ? (producer == 0 ? 100u : 7u)
                    : (producer == 0 ? 200u : 11u);
                auto* mask = journal.Append(UINT64_C(0xbef0000000000000) + appended,
                                             page, producer);
                for (size_t byte = 0; byte < width; ++byte)
                    mask[byte] = static_cast<uint8_t>(
                        appended * 31u + byte * 73u + (appended >> 8u));
            }
        };
        append_until(half + 17u);
        Require(journal.readable_records() == half &&
                    journal.pending_records() == half + 17u &&
                    journal.written_bytes() == 2u * Journal::kBlockBytes,
                "partial admission fixture exposed its mutable writer tail");
        Require(PlanStreamingRouteBatchRecords(journal.readable_records(), target,
                                               full, false, false) == 0,
                "ordinary admission should still wait for the full target");
        const size_t first_take = PlanStreamingRouteBatchRecords(
            journal.readable_records(), target, full, false, true);
        Require(first_take == half && first_take < target,
                "half-capacity sealed prefix was withheld before producer EOF");
        std::array<uint64_t, producers> pages{100, 6, 0};
        auto frontier = [&](size_t producer) { return pages[producer]; };
        Require(!journal.BeginPublishedBatch(first_take, producers, frontier) &&
                    journal.pending_records() == half + 17u,
                "partial target bypassed its contributing producer frontier");
        pages[1] = 7;
        const auto first = journal.BeginPublishedBatch(first_take, producers, frontier);
        Require(first && first->first_record == 0 && first->first_offset == 0 &&
                    first->records == half && first->block_count == 2,
                "published partial target did not capture its exact extent");
        size_t seen = 0;
        uint64_t physical_read = 0;
        auto read_block = [&](const Journal::PublishedBatchReadExtent& extent,
                              size_t block) {
            const auto view = journal.ReadPublishedBatchBlock(
                extent, block, journal.BatchReadBuffer(), producers, frontier);
            Require(view.ahead_of_global_minimum,
                    "unrelated unpublished producer blocked the admitted prefix");
            for (size_t i = 0; i < view.count; ++i, ++seen) {
                const auto* record = view.records + i * (8u + width);
                uint64_t hash;
                std::memcpy(&hash, record, sizeof(hash));
                Require(hash == UINT64_C(0xbef0000000000000) + seen,
                        "partial admission lost, repeated or reordered a route");
                for (size_t byte = 0; byte < width; ++byte)
                    Require(record[8u + byte] == static_cast<uint8_t>(
                                seen * 31u + byte * 73u + (seen >> 8u)),
                            "partial admission detached exact wide provenance");
            }
            physical_read += view.physical_read_bytes;
        };
        read_block(*first, 0);
        // Appender ownership can progress while a consumer extent is live.
        // Its mutable tail must neither change that extent nor require Finish.
        append_until(target + 31u);
        read_block(*first, 1);
        journal.CommitPublishedBatch(*first);
        Require(seen == half && journal.readable_records() == half &&
                    journal.pending_records() == half + 31u,
                "partial commit consumed a later append or the mutable tail");

        // A new generation of appends also remains legal after partial commit.
        const size_t total = 5u * full + 13u;
        append_until(total);
        const size_t second_take = PlanStreamingRouteBatchRecords(
            journal.readable_records(), target, full, false, true);
        Require(second_take == 3u * full &&
                    !journal.BeginPublishedBatch(second_take, producers, frontier),
                "later partial target ignored its own producer requirements");
        pages = {200, 11, 0};
        const auto second = journal.BeginPublishedBatch(second_take, producers, frontier);
        Require(second && second->first_record == half &&
                    second->first_offset == 2u * Journal::kBlockBytes &&
                    second->block_count == 3,
                "later partial target did not retain the advanced journal cursor");
        for (size_t block = 0; block < second->block_count; ++block)
            read_block(*second, block);
        journal.CommitPublishedBatch(*second);
        Require(journal.readable_records() == 0 && journal.pending_records() == 13 &&
                    !journal.BeginPublishedBatch(13, producers, frontier) &&
                    journal.physical_written_bytes() == 5u * Journal::kBlockBytes &&
                    journal.written_bytes() == 5u * Journal::kBlockBytes,
                "pre-EOF consumption sealed or exposed the mutable writer tail");
        journal.Finish();
        const size_t tail_take = PlanStreamingRouteBatchRecords(
            journal.readable_records(), target, full, true, false);
        Require(tail_take == 13, "final drain withheld the small terminal block");
        const auto tail = journal.BeginPublishedBatch(tail_take, producers, frontier);
        Require(tail && tail->first_record == 5u * full && tail->block_count == 1,
                "final RAM tail did not follow both partial consumer extents");
        read_block(*tail, 0);
        journal.CommitPublishedBatch(*tail);
        Require(seen == total && journal.pending_records() == 0 &&
                    journal.readable_records() == 0 &&
                    physical_read == 5u * Journal::kBlockBytes &&
                    journal.physical_written_bytes() == physical_read &&
                    journal.written_bytes() == 6u * Journal::kBlockBytes,
                "partial/final drain lost routes or added a terminal disk round trip");
        Require(pipeline.GetStats().scratch_write_bytes == physical_read &&
                    pipeline.GetStats().scratch_read_bytes == physical_read + 8192u &&
                    pipeline.GetStats().scratch_live_bytes == physical_read,
                "partial admission changed aligned probe/data memory accounting");
    }
    Require(pipeline.GetStats().scratch_live_bytes == 0,
            "partial-admission journal did not release physical scratch");
}

int main() {
    using Journal = axiom::detail::StreamingRouteJournal;
    char directory[] = "/tmp/axiom-stream-journal-XXXXXX";
    Require(::mkdtemp(directory) != nullptr, "mkdtemp");
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::filesystem::remove_all(path); }
    } cleanup{directory};
    CheckReadyFirstTraversal();
    CheckBulkAppend(directory);
    CheckTerminalRamHandoff(directory);
    CheckPublishedBatchReadFailures(directory);
    Check128ProducerBatch(directory);
    CheckPartialBatchBeforeFinish(directory);
    axiom::CompactionRoutePipeline pipeline(2);
    for (const size_t mask_bytes : {size_t{1}, size_t{2}, size_t{9}}) {
        const std::string path = std::string(directory) + "/test-bottom-epoch-stream.route";
        uint64_t expected_written = 0;
        {
            Journal journal(path, mask_bytes, &pipeline);
            const size_t count = 3 * journal.block_records() + 13;
            const uint8_t* records = nullptr;
            size_t available = 0;
            Require(!journal.Peek(UINT64_MAX, &records, &available), "empty journal");
            for (size_t i = 0; i < count; ++i) {
                uint8_t* mask = journal.Append(UINT64_C(0xfedcba0000000000) + i,
                                                1 + i / 7);
                for (size_t j = 0; j < mask_bytes; ++j) {
                    Require(mask[j] == 0, "new provenance must be zero");
                    mask[j] = static_cast<uint8_t>(i + j * 13);
                }
            }
            // Three full blocks and a partial block must fit exactly the same
            // two direct-I/O buffers as an arbitrarily long producer stream.
            journal.Seal();
            expected_written = 4 * Journal::kBlockBytes;
            Require(journal.written_bytes() == expected_written, "aligned scratch size");
            Require(journal.pending_records() == count, "pending count before publication");
            Require(!journal.Peek(0, &records, &available), "unpublished data exposed");
            const uint64_t first_end = 1 + (journal.block_records() - 1) / 7;
            Require(!journal.Peek(first_end - 1, &records, &available), "split block exposed");
            Require(journal.Peek(first_end, &records, &available), "complete frontier withheld");
            size_t seen = 0;
            do {
                for (size_t i = 0; i < available; ++i, ++seen) {
                    const uint8_t* record = records + i * (8 + mask_bytes);
                    uint64_t hash;
                    std::memcpy(&hash, record, sizeof(hash));
                    Require(hash == UINT64_C(0xfedcba0000000000) + seen, "hash order/value");
                    for (size_t j = 0; j < mask_bytes; ++j)
                        Require(record[8 + j] == static_cast<uint8_t>(seen + j * 13),
                                "exact wide provenance");
                }
                journal.Consume();
            } while (journal.Peek(UINT64_MAX, &records, &available));
            Require(seen == count && journal.pending_records() == 0, "journal conservation");
            // Buffer reuse after completely draining does not rewind offsets
            // or expose a not-yet-sealed tail.
            *journal.Append(42, 1000000) = 1;
            Require(!journal.Peek(UINT64_MAX, &records, &available), "unsealed tail exposed");
            journal.Seal();
            Require(!journal.Peek(999999, &records, &available), "tail frontier ignored");
            Require(journal.Peek(1000000, &records, &available) && available == 1,
                    "tail did not publish");
            journal.Consume();
            expected_written += Journal::kBlockBytes;
            Require(pipeline.GetStats().scratch_live_bytes == expected_written,
                    "live scratch not accounted");
        }
        Require(!std::filesystem::exists(path), "scratch not unlinked");
        Require(pipeline.GetStats().scratch_live_bytes == 0, "scratch charge not released");
    }
    const auto stats = pipeline.GetStats();
    Require(stats.scratch_read_bytes == stats.scratch_write_bytes, "scratch I/O conservation");
    {
        const std::string path = std::string(directory) + "/unordered-bottom-epoch-stream.route";
        Journal journal(path, 1, &pipeline, false);
        // Interleaved producers may append relative pages out of order. A
        // block is gated by its MAXIMUM page, never the final appended page.
        *journal.Append(1, 100) = 1;
        *journal.Append(2, 3) = 2;
        journal.Seal();
        const uint8_t* records = nullptr;
        size_t count = 0;
        Require(!journal.Peek(3, &records, &count), "fast producer escaped watermark");
        Require(journal.Peek(100, &records, &count) && count == 2, "watermark did not advance");
        journal.Consume();
        *journal.Append(3, 4) = 4;
        journal.Seal();
        Require(journal.Peek(4, &records, &count) && count == 1,
                "block maximum was not reset");
        journal.Consume();
        Require(journal.pending_records() == 0 && journal.readable_records() == 0,
                "unordered journal failed conservation");
    }
    {
        // Fast and slow producers contribute to the SAME block. Neither an
        // unrelated stopped producer nor the fast producer's page number may
        // hold back records whose own replacement pages are all published.
        Journal journal(std::string(directory) + "/frontiers-bottom-epoch-stream.route",
                        1, &pipeline, false, 3);
        static_assert(Journal::kResidentBytes == 128u * 1024u,
                      "producer dependencies must not add resident buffers");
        Require(journal.block_records() ==
                    (Journal::kBlockBytes - sizeof(Journal::Header) - 3u * 8u) / 9u,
                "producer requirements must occupy the existing block");
        *journal.Append(1, 100, 0) = 1;
        *journal.Append(2, 3, 1) = 2;
        journal.Seal();
        std::array<uint64_t, 3> pages{100, 2, 0};
        auto frontier = [&](size_t producer) { return pages[producer]; };
        const uint8_t* records = nullptr;
        size_t count = 0;
        bool early = false;
        Require(!journal.PeekPublished(3, frontier, &records, &count),
                "unpublished contributing producer exposed");
        pages[0] = UINT64_MAX;
        Require(!journal.PeekPublished(3, frontier, &records, &count),
                "finished producer bypassed another producer's publication");
        pages[1] = 3;
        Require(!journal.Peek(0, &records, &count), "legacy minimum should block");
        Require(journal.PeekPublished(3, frontier, &records, &count, &early) &&
                    count == 2 && early,
                "unrelated zero frontier blocked independently published pages");
        Require(records[8] == 1 && records[17] == 2,
                "producer dependency header changed provenance offsets");
        journal.Consume();
        *journal.Append(3, 4, 1) = 4;
        Require(!journal.PeekPublished(3, frontier, &records, &count),
                "unsealed producer block exposed");
        journal.Seal();
        Require(!journal.PeekPublished(3, frontier, &records, &count),
                "next block ignored its own publication frontier");
        pages[1] = 4;
        Require(journal.PeekPublished(3, frontier, &records, &count) && count == 1,
                "independent producer tail failed publication");
        journal.Consume();
        bool rejected = false;
        try { journal.Append(4, 5, 3); }
        catch (const std::invalid_argument&) { rejected = true; }
        Require(rejected && journal.pending_records() == 0, "invalid producer appended");
        rejected = false;
        try { journal.PeekPublished(2, frontier, &records, &count); }
        catch (const std::invalid_argument&) { rejected = true; }
        Require(rejected, "mismatched producer-frontier shape accepted");
    }
    {
        // Automatic rollover retains cumulative producer requirements. Once
        // consumed, those requirements stay satisfied by monotonic frontiers.
        Journal journal(std::string(directory) + "/rollover-bottom-epoch-stream.route",
                        9, &pipeline, false, 2);
        const size_t full = journal.block_records();
        for (size_t i = 0; i < full; ++i) *journal.Append(i, 100, 0) = 1;
        *journal.Append(full, 1, 1) = 2;
        journal.Seal();
        std::array<uint64_t, 2> pages{100, 0};
        auto frontier = [&](size_t producer) { return pages[producer]; };
        const uint8_t* records = nullptr;
        size_t count = 0;
        Require(journal.PeekPublished(2, frontier, &records, &count) && count == full,
                "full independent producer block failed");
        journal.Consume();
        Require(!journal.PeekPublished(2, frontier, &records, &count),
                "rollover tail exposed before its producer published");
        // A regressed test frontier must reveal that producer zero's earlier
        // requirement remains in the prefix summary. Real frontiers never
        // regress, so already consumed prefixes cannot re-block the tail.
        pages = {0, 1};
        Require(!journal.PeekPublished(2, frontier, &records, &count),
                "cumulative producer requirement was lost across rollover");
        pages = {100, 1};
        Require(journal.PeekPublished(2, frontier, &records, &count) && count == 1,
                "consumed producer requirement blocked monotonic progress");
        Require(records[8] == 2, "wide rollover provenance changed");
        journal.Consume();
        Require(journal.pending_records() == 0, "producer rollover lost records");
    }
    {
        // The head is readable, but dispatch must wait until the COMPLETE
        // coalesced target is ready. Probe the last header in the same read
        // buffer, reuse it while waiting, then reload actual records exactly.
        axiom::CompactionRoutePipeline batch_pipeline(2);
        {
            Journal journal(std::string(directory) + "/batch-bottom-epoch-stream.route",
                            9, &batch_pipeline, false, 3);
            const size_t full = journal.block_records();
            const size_t total = 2 * full + 13;
            for (size_t i = 0; i < total; ++i) {
                const size_t producer = i < full || i >= 2 * full ? 0 : 1;
                const uint64_t page = i < full ? 100 : i < 2 * full ? 7 : 150;
                auto* mask = journal.Append(UINT64_C(0xba7c000000000000) + i,
                                             page, producer);
                for (size_t byte = 0; byte < 9; ++byte)
                    mask[byte] = static_cast<uint8_t>(i + 31 * byte);
            }
            journal.Seal();
            std::array<uint64_t, 3> pages{100, 6, 0};
            auto frontier = [&](size_t producer) { return pages[producer]; };
            const uint8_t* records = nullptr;
            size_t count = 0;
            Require(journal.PeekPublished(3, frontier, &records, &count) && count == full,
                    "batch fixture head must already be ready");
            Require(!journal.BatchPublished(2 * full, 3, frontier),
                    "head readiness prematurely admitted the whole batch");
            const uint64_t cached_read_bytes = batch_pipeline.GetStats().scratch_read_bytes;
            Require(cached_read_bytes == Journal::kBlockBytes + 4096u,
                    "batch header probe did not account exact aligned I/O");
            Require(!journal.BatchPublished(2 * full, 3, frontier) &&
                        batch_pipeline.GetStats().scratch_read_bytes == cached_read_bytes,
                    "waiting reread the same batch probe header");
            bool rejected = false;
            try { journal.Consume(); }
            catch (const std::logic_error&) { rejected = true; }
            Require(rejected && journal.pending_records() == total,
                    "header probe became a consumable data block");
            // Deliberately regress the first producer in this test to prove
            // that the last block summarizes BOTH blocks, not only itself.
            pages = {99, 7, 0};
            Require(!journal.BatchPublished(2 * full, 3, frontier),
                    "last-block probe forgot earlier producer requirements");
            pages[0] = 100;
            Require(journal.BatchPublished(2 * full, 3, frontier),
                    "ready independent prefix waited for unrelated producer");
            Require(batch_pipeline.GetStats().scratch_read_bytes == cached_read_bytes,
                    "frontier advance unnecessarily reread cached requirements");
            size_t seen = 0;
            auto consume_one = [&](size_t expected_count) {
                Require(journal.PeekPublished(3, frontier, &records, &count) &&
                            count == expected_count,
                        "admitted batch data did not reload at the cursor");
                for (size_t i = 0; i < count; ++i, ++seen) {
                    uint64_t hash;
                    std::memcpy(&hash, records + i * 17u, 8);
                    Require(hash == UINT64_C(0xba7c000000000000) + seen,
                            "probe changed record position or hash");
                    for (size_t byte = 0; byte < 9; ++byte)
                        Require(records[i * 17u + 8u + byte] ==
                                    static_cast<uint8_t>(seen + 31 * byte),
                                "probe changed wide provenance");
                }
                journal.Consume();
            };
            consume_one(full);
            consume_one(full);
            Require(!journal.BatchPublished(13, 3, frontier),
                    "partial final tail ignored its producer frontier");
            const uint64_t tail_probe_bytes = batch_pipeline.GetStats().scratch_read_bytes;
            Require(tail_probe_bytes == 3u * Journal::kBlockBytes + 8192u &&
                        !journal.BatchPublished(13, 3, frontier) &&
                        batch_pipeline.GetStats().scratch_read_bytes == tail_probe_bytes,
                    "tail probe accounting or cached reuse failed");
            rejected = false;
            try { (void)journal.BatchPublished(12, 3, frontier); }
            catch (const std::logic_error&) { rejected = true; }
            Require(rejected, "batch target was allowed to split a block");
            pages[0] = 150;
            Require(journal.BatchPublished(13, 3, frontier),
                    "complete partial terminal tail was withheld");
            consume_one(13);
            Require(seen == total && journal.pending_records() == 0,
                    "coalesced batch lost records");
            Require(batch_pipeline.GetStats().scratch_read_bytes ==
                        4u * Journal::kBlockBytes + 8192u &&
                        batch_pipeline.GetStats().scratch_write_bytes ==
                        3u * Journal::kBlockBytes,
                    "batch probe/data I/O accounting mismatch");
        }
        Require(batch_pipeline.GetStats().scratch_live_bytes == 0,
                "batch journal scratch did not release");
        {
            // Generic manually sealed intermediate partial blocks remain
            // usable through ordinary Peek, but batch indexing must reject
            // their non-packed layout explicitly rather than skip records.
            Journal journal(std::string(directory) + "/partial-batch-bottom-epoch-stream.route",
                            1, &batch_pipeline, false, 2);
            *journal.Append(1, 1, 0) = 1;
            journal.Seal();
            *journal.Append(2, 1, 1) = 2;
            journal.Seal();
            auto frontier = [](size_t) { return uint64_t{1}; };
            bool rejected = false;
            try { (void)journal.BatchPublished(1, 2, frontier); }
            catch (const std::logic_error&) { rejected = true; }
            Require(rejected, "nonterminal partial block accepted by batch indexing");
            const uint8_t* records = nullptr;
            size_t count = 0;
            for (uint8_t expected : {uint8_t{1}, uint8_t{2}}) {
                Require(journal.PeekPublished(2, frontier, &records, &count) &&
                            count == 1 && records[8] == expected,
                        "ordinary partial-block API stopped working");
                journal.Consume();
            }
            Require(journal.pending_records() == 0, "partial-block API lost records");
        }
        Require(batch_pipeline.GetStats().scratch_live_bytes == 0,
                "partial journal scratch did not release");
    }
    {
        size_t seen = 0;
        axiom::detail::StreamingRouteProducerBuffer producer(2,
            [&](const uint8_t* records, size_t count) {
                for (size_t i = 0; i < count; ++i, ++seen) {
                    uint64_t hash, page;
                    std::memcpy(&hash, records + i * 18u, 8);
                    std::memcpy(&page, records + i * 18u + 8u, 8);
                    Require(hash == seen && page == seen / 9u, "producer record order");
                    Require(records[i * 18u + 16u] == static_cast<uint8_t>(seen) &&
                            records[i * 18u + 17u] == 0x81, "producer exact provenance");
                }
            });
        for (size_t i = 0; i < 10000; ++i) {
            uint8_t* mask = producer.Append(i, i / 9u);
            mask[0] = static_cast<uint8_t>(i);
            mask[1] = 0x81;
        }
        producer.Flush();
        Require(seen == 10000 && producer.pending_records() == 0, "producer staging drain");
    }
    for (unsigned bits : {0u, 1u, 4u, 8u}) {
        for (size_t width : {size_t{1}, size_t{2}, size_t{9}}) {
            size_t seen = 0;
            std::vector<bool> visited(10000, false);
            axiom::detail::StreamingRouteProducerBuffer producer(width,
                [&](uint8_t* records, size_t count) {
                    const auto boundaries = axiom::detail::PartitionStreamingProducerRecords(
                        records, count, width, bits);
                    Require(boundaries[size_t{1} << bits] == count, "partition count");
                    for (size_t d = 0; d < (size_t{1} << bits); ++d) {
                        for (size_t i = boundaries[d]; i < boundaries[d + 1]; ++i) {
                            const auto* record = records + i * (16u + width);
                            uint64_t hash, id;
                            std::memcpy(&hash, record, 8);
                            std::memcpy(&id, record + 8, 8);
                            Require((bits == 0 ? 0 : hash >> (64u - bits)) == d,
                                    "producer split wrong hash shard");
                            Require(id < visited.size() && !visited[id], "producer lost/duplicated record");
                            visited[id] = true;
                            for (size_t b = 0; b < width; ++b)
                                Require(record[16u + b] == static_cast<uint8_t>(id + b * 31u),
                                        "partition detached page/provenance");
                            ++seen;
                        }
                    }
                });
            for (uint64_t i = 0; i < 10000; ++i) {
                auto* mask = producer.Append(i * UINT64_C(0x9e3779b97f4a7c15), i);
                for (size_t b = 0; b < width; ++b)
                    mask[b] = static_cast<uint8_t>(i + b * 31u);
            }
            producer.Flush();
            Require(seen == 10000, "producer partition conservation");
        }
    }
    {
        // Four serialized appenders share one write buffer while the consumer
        // independently reads completed blocks. Neither side shares its data
        // buffer; release/acquire publication must expose complete records.
        Journal journal(std::string(directory) + "/parallel-bottom-epoch-stream.route",
                        2, &pipeline, false, 4);
        constexpr size_t per_writer = 20000;
        constexpr size_t total = 4 * per_writer;
        std::array<std::atomic<uint64_t>, 4> frontiers{};
        std::mutex append_mutex;
        std::thread reader([&] {
            size_t seen = 0;
            std::vector<bool> visited(total, false);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            while (seen < total) {
                const uint8_t* records = nullptr;
                size_t count = 0;
                if (!journal.PeekPublished(4, [&](size_t producer) {
                        return frontiers[producer].load(std::memory_order_acquire);
                    }, &records, &count)) {
                    Require(std::chrono::steady_clock::now() < deadline, "concurrent journal stalled");
                    std::this_thread::yield();
                    continue;
                }
                for (size_t i = 0; i < count; ++i) {
                    uint64_t id;
                    std::memcpy(&id, records + i * 10u, 8);
                    Require(id < total && !visited[id], "concurrent record conservation");
                    Require(frontiers[id / per_writer].load(std::memory_order_acquire) >=
                                id % per_writer + 1,
                            "concurrent route preceded its producer publication");
                    visited[id] = true;
                    Require(records[i * 10u + 8u] == static_cast<uint8_t>(id) &&
                            records[i * 10u + 9u] == static_cast<uint8_t>(id >> 8u),
                            "incomplete concurrent provenance publication");
                    ++seen;
                }
                journal.Consume();
                Require(journal.readable_records() <= total, "concurrent readable count underflow");
            }
        });
        std::vector<std::thread> writers;
        for (size_t writer = 0; writer < 4; ++writer) {
            writers.emplace_back([&, writer] {
                for (size_t first = 0; first < per_writer; first += 64) {
                    std::lock_guard<std::mutex> lock(append_mutex);
                    const size_t end = std::min(first + 64, per_writer);
                    std::array<uint8_t, 64u * 18u> packed{};
                    for (size_t i = first; i < end; ++i) {
                        const uint64_t id = writer * per_writer + i;
                        const uint64_t page = i + 1;
                        uint8_t* mask;
                        if ((writer & 1u) == 0) mask = journal.Append(id, page, writer);
                        else {
                            auto* record = packed.data() + (i - first) * 18u;
                            std::memcpy(record, &id, 8);
                            std::memcpy(record + 8, &page, 8);
                            mask = record + 16;
                        }
                        mask[0] = static_cast<uint8_t>(id);
                        mask[1] = static_cast<uint8_t>(id >> 8u);
                    }
                    if ((writer & 1u) != 0)
                        journal.AppendProducerRecords(packed.data(), end - first, writer);
                    frontiers[writer].store(end, std::memory_order_release);
                }
            });
        }
        for (auto& writer : writers) writer.join();
        // The reader is still concurrently walking older disk blocks when
        // this publishes the immutable terminal write buffer from RAM.
        journal.Finish();
        reader.join();
        Require(journal.pending_records() == 0, "concurrent journal did not drain");
    }
    Require(pipeline.GetStats().scratch_live_bytes == 0, "final scratch did not drain");
    Require(pipeline.GetStats().scratch_read_bytes == pipeline.GetStats().scratch_write_bytes,
            "producer frontier tests lost scratch I/O accounting");
    std::cout << "streaming journal independent frontiers, provenance, reuse and accounting passed\n";
}
