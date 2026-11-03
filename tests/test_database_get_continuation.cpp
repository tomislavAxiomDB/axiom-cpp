// A record that starts inside its fence must remain readable to completion,
// including key/value lengths and payload on continuation-only pages.
#include "database.h"
#include "record_page.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include <unistd.h>

namespace {
using Bytes = std::vector<uint8_t>;
struct Record { Bytes key; Bytes value; };
struct Case {
    const char* name;
    size_t prefix_value_bytes;
    size_t key_bytes;
    size_t value_bytes;
    size_t record_start;
    size_t value_length_start;
    size_t after_value;
};
void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
Bytes Pattern(size_t size, uint8_t seed) {
    Bytes result(size);
    for (size_t n = 0; n < size; ++n)
        result[n] = static_cast<uint8_t>(seed + n * 37);
    return result;
}
Bytes Key(size_t size, uint8_t first) {
    auto key = Pattern(size, 0x41);
    key.front() = first;
    return key;
}
Bytes Varint(size_t value) {
    Bytes bytes{static_cast<uint8_t>(value & 0x7f)};
    while ((value >>= 7) != 0)
        bytes.insert(bytes.begin(), static_cast<uint8_t>(0x80 | (value & 0x7f)));
    return bytes;
}
axiom::DatabaseConfig Config(const std::string& path, bool routed, uint32_t format) {
    axiom::DatabaseConfig c;
    c.data_directory = path; c.disable_wal = true;
    c.record_format_version = format;
    c.size_tiered = true; c.fixed_run_size = true;
    c.align_small_records = false; c.chunk_num_pages = 1;
    c.k_l0 = 16; c.k_general = 16; c.l0_max_generations = 16;
    c.num_memtables = 1; c.adaptive_memtable_shards = false;
    c.max_memtable_size = 256u << 10; c.memtable_pipeline_budget_bytes = 8u << 20;
    c.memtable_expected_entry_bytes = 64; c.max_immutable_memtable_sets = 2;
    c.flush_backlog_slowdown_sets = 1; c.flush_backlog_stop_sets = 2;
    c.delayed_write_bytes_per_sec = 0;
    c.num_flush_threads = 1; c.num_flush_sort_threads = 1;
    c.num_compaction_threads = 1; c.merge_partitions = 1;
    c.trlmap_bit_space_power = 12; c.trlmap_lookahead_bits = 8;
    c.malloc_trim_interval_ms = 0; c.page_cache_bytes = 0;
    c.trlmap_routed_reads = routed;
    return c;
}
void Check(axiom::Database& db, const Bytes& key, const Bytes* expected) {
    Bytes value; std::error_code error;
    const bool found = db.Get(key.data(), key.size(), value, error);
    Require(!error, "Get returned error: " + error.message());
    Require(found == (expected != nullptr), "Get presence mismatch");
    if (expected) Require(value == *expected, "Get exact-value mismatch");
}
// Verify real flushed SST geometry, not just the fixture's intended sizes.
// All file access here is read-only; no metadata or routing hooks are used.
void CheckGeometry(const std::string& path, const Case& test,
                   const std::vector<Record>& records) {
    std::filesystem::path sst;
    for (const auto& entry : std::filesystem::directory_iterator(path)) {
        if (entry.path().extension() != ".sst") continue;
        Require(sst.empty(), "fixture unexpectedly has multiple SST files");
        sst = entry.path();
    }
    Require(!sst.empty(), "fixture has no flushed SST");
    const auto length = std::filesystem::file_size(sst);
    Require(length > 0 && length <= 5 * 4096 && length % 4096 == 0,
            "unexpected fixture SST size");
    Bytes disk(length);
    std::ifstream input(sst, std::ios::binary);
    input.read(reinterpret_cast<char*>(disk.data()), static_cast<std::streamsize>(disk.size()));
    Require(input.good(), "cannot read fixture SST");
    axiom::BucketMetadata metadata;
    const std::string stem = sst.stem().string();
    // Metadata belongs to the logical bucket; SST names also carry a durable
    // physical file number before their final page-file suffix.
    const auto error = metadata.load_from_disk(path, stem.substr(0, stem.find('-', 7)));
    Require(!error, "cannot load persisted fixture metadata");
    // New SSTs use the checksummed layout: header [0, 2), records [2, 4092),
    // XXH3 trailer [4092, 4096). The case coordinates below assume it.
    Require(metadata.page_format == axiom::kChecksummedPageFormat,
            "new fixture SST does not use the checksummed page layout");
    const size_t page_end = axiom::RecordPageEnd(metadata.page_format);

    size_t cursor = 2;
    std::vector<size_t> first_starts(disk.size() / 4096, 0);
    auto check_bytes = [&](const Bytes& expected) {
        for (uint8_t byte : expected) {
            Require(cursor < disk.size() && disk[cursor] == byte,
                    "SST byte mismatch at " + std::to_string(cursor));
            if (++cursor % 4096 == page_end) cursor += 4096 - page_end + 2;
        }
    };
    const size_t target_index = test.prefix_value_bytes ? 1 : 0;
    for (size_t n = 0; n < records.size(); ++n) {
        if (first_starts[cursor / 4096] == 0)
            first_starts[cursor / 4096] = cursor % 4096;
        if (n == target_index) Require(cursor == test.record_start, "wrong record start");
        check_bytes(Varint(records[n].key.size() +
                           (metadata.record_format == axiom::kTypedRecordFormat)));
        check_bytes(records[n].key);
        if (metadata.record_format == axiom::kTypedRecordFormat)
            check_bytes(Varint((n << 3) | 1));
        if (n == target_index)
            Require(cursor == test.value_length_start, "wrong value-varint start");
        check_bytes(Varint(records[n].value.size()));
        check_bytes(records[n].value);
        if (n == target_index) Require(cursor == test.after_value, "wrong value end");
    }
    for (size_t page = 0; page < first_starts.size(); ++page) {
        Require(metadata.is_page_valid(page) == (first_starts[page] != 0),
                "continuation-only page validity mismatch");
        if (first_starts[page]) {
            const size_t header = (size_t(disk[page * 4096]) << 8) | disk[page * 4096 + 1];
            Require(header == first_starts[page], "wrong first-record page header");
        }
    }
    Require(metadata.find_candidate_page(records[target_index].key) == 0,
            "target did not route to its entry-start page");
    if (test.value_bytes > 8192) {
        Require(!metadata.is_page_valid(1) && !metadata.is_page_valid(2),
                "multi-page value lacks continuation-only pages");
        Require(metadata.fence_page_limit(0) == 3 &&
                    metadata.readable_page_limit(0) == 4,
                "multi-page value must finish beyond its entry-start fence");
    }
    Require(cursor < disk.size(), "fixture lacks a padding sentinel");
    for (size_t n = cursor; n < disk.size(); ++n)
        Require(n % 4096 >= page_end || disk[n] == 0, "nonzero SST tail padding");
}
void CheckReads(axiom::Database& db, const std::vector<Record>& records, bool routed) {
    for (const auto& record : records) Check(db, record.key, &record.value);
    // A differently-sized absent key ordered after every record reaches the
    // final page's zero-length sentinel in the non-routed candidate walk.
    const auto before = db.GetReadStats();
    Check(db, Key(17, 0xff), nullptr);
    if (!routed)
        Require(db.GetReadStats().page_reads > before.page_reads,
                "padding miss never reached the on-disk scanner");
}
void Run(const std::string& path, const Case& test, bool routed, uint32_t format) {
    const auto config = Config(path, routed, format);
    std::vector<Record> records;
    if (test.prefix_value_bytes)
        records.push_back({Key(1, 0x10), Pattern(test.prefix_value_bytes, 0x63)});
    records.push_back({Key(test.key_bytes, 0x20), Pattern(test.value_bytes, 0x87)});
    records.push_back({Key(1, 0xf0), Pattern(7, 0xa9)});
    {
        axiom::Database db(config);
        for (const auto& record : records) {
            const auto error = db.Put(record.key.data(), record.key.size(),
                                      record.value.data(), record.value.size());
            if (error) throw std::system_error(error, "fixture Put");
        }
        db.ForceFlush();
        CheckGeometry(path, test, records);
        CheckReads(db, records, routed);
    }
    {
        // Closing completes the partial L0 generation. Reopening may start
        // its promotion immediately, creating an output SST beside its input.
        // Inspect the stable persisted layout before starting those workers;
        // the reopened reads below still run with normal background activity.
        CheckGeometry(path, test, records);
        axiom::Database reopened(config);
        CheckReads(reopened, records, routed);
    }
    std::cout << "get-continuation passed case=" << test.name
              << " routed=" << routed << " format=" << format << " reopen=1\n";
}
}  // namespace

int main() {
    char pattern[] = "/tmp/axiom-get-continuation-XXXXXX";
    const char* created = ::mkdtemp(pattern);
    if (!created) return 2;
    const std::filesystem::path directory(created);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(path, error); }
    } cleanup{directory};
    try {
        // Coordinates are physical SST byte offsets in the checksummed layout:
        // records end at byte 4092 of each page, its 4-byte checksum follows,
        // and the next page reserves two header bytes, including when a field
        // ends exactly at the boundary. Each case keeps the same distance from
        // the end of the record area as it had in the unchecksummed layout.
        const Case cases[] = {
            {"key-length-varint-crosses", 4085, 128, 257, 4091, 4227, 4486},
            {"matching-key-crosses", 4077, 32, 257, 4083, 4122, 4381},
            {"value-length-varint-crosses", 4068, 16, 257, 4074, 4091, 4356},
            {"key-ends-at-boundary", 4069, 16, 257, 4075, 4098, 4357},
            {"value-ends-at-boundary", 0, 16, 4071, 2, 19, 4098},
            {"multi-page-value", 0, 16, 12419, 2, 19, 12458},
            {"tail-padding", 0, 16, 31, 2, 19, 51},
        };
        const Case typed_cases[] = {
            {"key-length-varint-crosses", 4084, 128, 257, 4091, 4228, 4487},
            {"matching-key-crosses", 4076, 32, 257, 4083, 4123, 4382},
            {"value-length-varint-crosses", 4066, 16, 257, 4073, 4091, 4356},
            {"key-ends-at-boundary", 4068, 16, 257, 4075, 4099, 4358},
            {"value-ends-at-boundary", 0, 16, 4070, 2, 20, 4098},
            {"multi-page-value", 0, 16, 12419, 2, 20, 12459},
            {"tail-padding", 0, 16, 31, 2, 20, 52},
        };
        for (uint32_t format : {axiom::kLegacyRecordFormat, axiom::kTypedRecordFormat})
            for (bool routed : {false, true})
                for (const auto& test : (format == axiom::kLegacyRecordFormat ? cases : typed_cases))
                    Run((directory / (std::string(test.name) + (routed ? "-routed-" : "-cold-") +
                                      std::to_string(format))).string(), test, routed, format);
        std::cout << "database Get continuation tests passed: 28 cases, 28 reopens\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "get-continuation test: " << error.what() << '\n';
        return 1;
    }
}
