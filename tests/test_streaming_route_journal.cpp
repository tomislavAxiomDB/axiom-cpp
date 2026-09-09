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

int main() {
    using Journal = axiom::detail::StreamingRouteJournal;
    char directory[] = "/tmp/axiom-stream-journal-XXXXXX";
    Require(::mkdtemp(directory) != nullptr, "mkdtemp");
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::filesystem::remove_all(path); }
    } cleanup{directory};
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
                        2, &pipeline, false);
        constexpr size_t per_writer = 20000;
        constexpr size_t total = 4 * per_writer;
        std::mutex append_mutex;
        std::thread reader([&] {
            size_t seen = 0;
            std::vector<bool> visited(total, false);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            while (seen < total) {
                const uint8_t* records = nullptr;
                size_t count = 0;
                if (!journal.Peek(UINT64_MAX, &records, &count)) {
                    Require(std::chrono::steady_clock::now() < deadline, "concurrent journal stalled");
                    std::this_thread::yield();
                    continue;
                }
                for (size_t i = 0; i < count; ++i) {
                    uint64_t id;
                    std::memcpy(&id, records + i * 10u, 8);
                    Require(id < total && !visited[id], "concurrent record conservation");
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
                        auto* mask = journal.Append(id, id);
                        mask[0] = static_cast<uint8_t>(id);
                        mask[1] = static_cast<uint8_t>(id >> 8u);
                    }
                }
            });
        }
        for (auto& writer : writers) writer.join();
        journal.Seal();
        reader.join();
        Require(journal.pending_records() == 0, "concurrent journal did not drain");
    }
    std::cout << "streaming journal frontier, provenance, reuse and accounting passed\n";
}
