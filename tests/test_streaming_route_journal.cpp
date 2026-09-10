#include "streaming_route_journal.h"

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

int main() {
    using Journal = axiom::detail::StreamingRouteJournal;
    char directory[] = "/tmp/axiom-stream-journal-XXXXXX";
    Require(::mkdtemp(directory) != nullptr, "mkdtemp");
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::filesystem::remove_all(path); }
    } cleanup{directory};
    Check128ProducerBatch(directory);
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
                    for (size_t i = first; i < std::min(first + 64, per_writer); ++i) {
                        const uint64_t id = writer * per_writer + i;
                        auto* mask = journal.Append(id, i + 1, writer);
                        mask[0] = static_cast<uint8_t>(id);
                        mask[1] = static_cast<uint8_t>(id >> 8u);
                    }
                    frontiers[writer].store(std::min(first + 64, per_writer),
                                             std::memory_order_release);
                }
            });
        }
        for (auto& writer : writers) writer.join();
        journal.Seal();
        reader.join();
        Require(journal.pending_records() == 0, "concurrent journal did not drain");
    }
    Require(pipeline.GetStats().scratch_live_bytes == 0, "final scratch did not drain");
    Require(pipeline.GetStats().scratch_read_bytes == pipeline.GetStats().scratch_write_bytes,
            "producer frontier tests lost scratch I/O accounting");
    std::cout << "streaming journal independent frontiers, provenance, reuse and accounting passed\n";
}
