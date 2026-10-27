#include "bucket_id_allocator.h"
#include "compaction.h"
#include "compaction_executor.h"
#include "database.h"
#include "flush.h"
#include "sorted_run_reader.h"
#include "varint.h"
#include "record_page.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <unistd.h>

namespace {

constexpr size_t kPageSize = 4096;
constexpr size_t kHeaderSize = 2;
constexpr size_t kRecords = 1000;
constexpr size_t kKeySize = 8;
constexpr size_t kValueSize = 120;
constexpr size_t kEncodedRecordSize = 1 + kKeySize + 1 + kValueSize;
constexpr size_t kRecordsPerPage = (axiom::kChecksummedPageEnd - kHeaderSize) / kEncodedRecordSize;

std::array<uint8_t, kKeySize> KeyFor(uint64_t value) {
    std::array<uint8_t, kKeySize> key{};
    for (size_t i = 0; i < key.size(); ++i) {
        key[key.size() - 1 - i] = static_cast<uint8_t>(value & 0xffu);
        value >>= 8;
    }
    return key;
}

std::array<uint8_t, kValueSize> ValueFor(uint64_t value) {
    std::array<uint8_t, kValueSize> bytes{};
    for (size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = static_cast<uint8_t>((value * 131 + i * 17) & 0xffu);
    return bytes;
}

std::string SstablePath(const std::filesystem::path& directory,
                        const std::string& bucket_id,
                        uint64_t sstable_id) {
    std::ostringstream path;
    path << (directory / bucket_id).string() << '-' << std::hex
         << std::setfill('0') << std::setw(4) << sstable_id << ".sst";
    return path.str();
}

bool ValidatePhysicalPacking(const std::string& path, size_t expected_records) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    input.seekg(0, std::ios::end);
    const std::streamoff bytes = input.tellg();
    input.seekg(0, std::ios::beg);
    const size_t expected_pages =
        (expected_records + kRecordsPerPage - 1) / kRecordsPerPage;
    if (bytes != static_cast<std::streamoff>(expected_pages * kPageSize)) {
        std::cerr << "unexpected aligned SST size: " << bytes
                  << " expected=" << expected_pages * kPageSize << '\n';
        return false;
    }

    size_t records = 0;
    for (size_t page_index = 0; page_index < expected_pages; ++page_index) {
        std::array<uint8_t, kPageSize> page{};
        input.read(reinterpret_cast<char*>(page.data()), page.size());
        if (input.gcount() != static_cast<std::streamsize>(page.size()))
            return false;
        if (!axiom::VerifyRecordPage(page.data(), axiom::kChecksummedPageFormat)) return false;
        const size_t first = (static_cast<size_t>(page[0]) << 8) | page[1];
        if (first != kHeaderSize) {
            std::cerr << "page " << page_index
                      << " first-record offset=" << first << '\n';
            return false;
        }

        size_t off = first;
        size_t page_records = 0;
        while (off < axiom::kChecksummedPageEnd && page[off] != 0) {
            const auto [key_len, key_varint] =
                axiom::DecodeVarint(page.data() + off, axiom::kChecksummedPageEnd - off);
            if (key_varint == 0 || key_len != kKeySize) return false;
            off += key_varint;
            if (off + key_len > axiom::kChecksummedPageEnd) return false;
            off += key_len;
            const auto [value_len, value_varint] =
                axiom::DecodeVarint(page.data() + off, axiom::kChecksummedPageEnd - off);
            if (value_varint == 0 || value_len != kValueSize) return false;
            off += value_varint;
            if (off + value_len > axiom::kChecksummedPageEnd) {
                std::cerr << "record straddled page " << page_index << '\n';
                return false;
            }
            off += value_len;
            ++page_records;
            ++records;
        }
        const size_t expected_on_page = std::min(
            kRecordsPerPage,
            expected_records - page_index * kRecordsPerPage);
        if (page_records != expected_on_page) {
            std::cerr << "page " << page_index << " records=" << page_records
                      << " expected=" << expected_on_page << '\n';
            return false;
        }
        if (off < axiom::kChecksummedPageEnd &&
            !std::all_of(page.begin() + static_cast<ptrdiff_t>(off), page.begin() + axiom::kChecksummedPageEnd,
                         [](uint8_t byte) { return byte == 0; })) {
            std::cerr << "nonzero aligned-page tail on page " << page_index << '\n';
            return false;
        }
    }
    return records == expected_records;
}

bool CheckQueuedRangeOutput(const std::filesystem::path& directory) {
    std::filesystem::create_directories(directory);
    constexpr size_t records = 8000;
    std::error_code error;
    for (size_t input = 0; input < 2; ++input) {
        auto table = std::make_unique<axiom::Memtable>(4u << 20, 130);
        for (size_t i = 0; i < records; i += input == 0 ? 1 : 2) {
            const auto key = KeyFor(i);
            const auto value = ValueFor(i + (input == 0 ? 0 : records));
            if (table->Put(key.data(), key.size(), value.data(), value.size(),
                    input * records + i + 1) != axiom::Memtable::PutResult::kInserted)
                return false;
        }
        const auto metadata = axiom::FlushMemtables({table.get()},
            "bucket-" + std::to_string(input), directory.string(),
            16, 16, 3, nullptr, error, nullptr, input == 0);
        if (!metadata || error) return false;
    }
    axiom::BucketIdAllocator allocator(directory.string(), 7);
    if (!allocator.RegisterCompactedRun(0, 1, records, error) || error ||
        !allocator.RegisterCompactedRun(1, records + 1, 2 * records, error) || error)
        return false;
    // The production planner supplies more ordinals than workers for large
    // inputs. Request the same shape directly on a small deterministic mixed-
    // format fixture: no benchmark-sized load or test-only production knob.
    axiom::CompactionExecutor executor(8, 64);
    const auto output = axiom::CompactRuns(
        directory.string(), {"bucket-0", "bucket-1"}, &allocator,
        16, 16, 3, true, nullptr, error,
        -1, 0, nullptr, -1, -1, nullptr, 64, nullptr,
        std::nullopt, std::nullopt, nullptr, nullptr, 0,
        nullptr, nullptr, nullptr, nullptr, nullptr, &executor);
    if (!output || error) return false;
    const auto stats = executor.GetStats();
    if (stats.tasks <= 8 || stats.peak_workers > 8 ||
        stats.active_workers != 0 || stats.queued_tasks != 0) {
        std::cerr << "queued range fixture did not retain eight live bodies\n";
        return false;
    }
    std::vector<std::string> paths;
    for (uint64_t id : output->sstable_ids)
        paths.push_back(SstablePath(directory, output->bucket_id, id));
    axiom::SortedRunReader reader;
    if (!reader.Open(paths, (directory / (output->bucket_id + ".vpmeta")).string(),
                     false, 0, false)) return false;
    std::vector<uint8_t> key, value;
    for (size_t i = 0; i < records; ++i) {
        const auto expected_key = KeyFor(i);
        const auto expected_value = ValueFor(i + (i % 2 == 0 ? records : 0));
        if (!reader.Next(key, value) ||
            !std::equal(key.begin(), key.end(), expected_key.begin(), expected_key.end()) ||
            !std::equal(value.begin(), value.end(), expected_value.begin(), expected_value.end())) {
            std::cerr << "queued range coverage/recency mismatch at " << i << '\n';
            return false;
        }
    }
    return !reader.Next(key, value);
}

}  // namespace

int main() {
    static_assert(kEncodedRecordSize == 130);
    static_assert(kRecordsPerPage == 31);

    const std::filesystem::path data_dir =
        std::filesystem::temp_directory_path() /
        ("axiom-page-aligned-format-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    } cleanup{data_dir};
    std::error_code error;
    std::filesystem::remove_all(data_dir, error);
    if (!std::filesystem::create_directories(data_dir, error) || error) {
        std::cerr << "cannot create test directory: " << error.message() << '\n';
        return 1;
    }

    auto memtable = std::make_unique<axiom::Memtable>(1u << 20, 130);
    for (size_t i = 0; i < kRecords; ++i) {
        const auto key = KeyFor(i);
        const auto value = ValueFor(i);
        if (memtable->Put(key.data(), key.size(), value.data(), value.size(), i + 1) !=
            axiom::Memtable::PutResult::kInserted) {
            std::cerr << "Put failed at " << i << '\n';
            return 1;
        }
    }
    const std::vector<axiom::Memtable*> memtables{memtable.get()};
    const auto metadata = axiom::FlushMemtables(
        memtables, "bucket-0", data_dir.string(), 16, 16, 3, nullptr, error,
        nullptr, true);
    if (!metadata || error || metadata->sstable_ids.size() != 1) {
        std::cerr << "aligned FlushMemtables failed: " << error.message() << '\n';
        return 1;
    }

    const std::string sst = SstablePath(
        data_dir, metadata->bucket_id, metadata->sstable_ids.front());
    if (!ValidatePhysicalPacking(sst, kRecords)) return 1;

    axiom::SortedRunReader reader;
    if (!reader.Open({sst}, (data_dir / "bucket-0.vpmeta").string(),
                     false, 0, false)) {
        std::cerr << "cannot open aligned run\n";
        return 1;
    }
    std::vector<uint8_t> key;
    std::vector<uint8_t> value;
    for (size_t i = 0; i < kRecords; ++i) {
        const auto expected_key_array = KeyFor(i);
        const auto expected_value_array = ValueFor(i);
        if (!reader.Next(key, value) ||
            !std::equal(key.begin(), key.end(), expected_key_array.begin(),
                        expected_key_array.end()) ||
            !std::equal(value.begin(), value.end(), expected_value_array.begin(),
                        expected_value_array.end())) {
            std::cerr << "aligned stream mismatch at " << i << '\n';
            return 1;
        }
    }
    if (reader.Next(key, value)) {
        std::cerr << "aligned stream contains extra records\n";
        return 1;
    }

    // Feed one aligned and one legacy-streamed run into compaction, then emit
    // aligned output. This proves mixed-format input, marker skipping in the
    // merge reader, and the compaction writer's page-seal branch together.
    auto second_memtable = std::make_unique<axiom::Memtable>(1u << 20, 130);
    for (size_t i = kRecords; i < 2 * kRecords; ++i) {
        const auto second_key = KeyFor(i);
        const auto second_value = ValueFor(i);
        if (second_memtable->Put(
                second_key.data(), second_key.size(), second_value.data(),
                second_value.size(), i + 1) !=
            axiom::Memtable::PutResult::kInserted) {
            std::cerr << "second Put failed at " << i << '\n';
            return 1;
        }
    }
    const std::vector<axiom::Memtable*> second_memtables{
        second_memtable.get()};
    const auto second_metadata = axiom::FlushMemtables(
        second_memtables, "bucket-1", data_dir.string(), 16, 16, 3, nullptr,
        error, nullptr, false);
    if (!second_metadata || error) {
        std::cerr << "legacy FlushMemtables failed: " << error.message() << '\n';
        return 1;
    }

    axiom::BucketIdAllocator allocator(data_dir.string(), 7);
    if (!allocator.RegisterCompactedRun(0, 1, kRecords, error) || error ||
        !allocator.RegisterCompactedRun(1, kRecords + 1, 2 * kRecords, error) ||
        error) {
        std::cerr << "cannot register compaction inputs: " << error.message()
                  << '\n';
        return 1;
    }
    const auto compacted = axiom::CompactRuns(
        data_dir.string(), {"bucket-0", "bucket-1"}, &allocator, 16, 16, 3,
        true, nullptr, error);
    if (!compacted || error || compacted->sstable_ids.size() != 1) {
        std::cerr << "aligned CompactRuns failed: " << error.message() << '\n';
        return 1;
    }
    const std::string compacted_sst = SstablePath(
        data_dir, compacted->bucket_id, compacted->sstable_ids.front());
    if (!ValidatePhysicalPacking(compacted_sst, 2 * kRecords)) return 1;

    reader.Close();
    if (!reader.Open({compacted_sst},
                     (data_dir / (compacted->bucket_id + ".vpmeta")).string(),
                     false, 0, false)) {
        std::cerr << "cannot open aligned compacted run\n";
        return 1;
    }
    for (size_t i = 0; i < 2 * kRecords; ++i) {
        const auto expected_key_array = KeyFor(i);
        const auto expected_value_array = ValueFor(i);
        if (!reader.Next(key, value) ||
            !std::equal(key.begin(), key.end(), expected_key_array.begin(),
                        expected_key_array.end()) ||
            !std::equal(value.begin(), value.end(), expected_value_array.begin(),
                        expected_value_array.end())) {
            std::cerr << "compacted stream mismatch at " << i << '\n';
            return 1;
        }
    }
    if (reader.Next(key, value)) {
        std::cerr << "compacted stream contains extra records\n";
        return 1;
    }

    // Finally exercise the point-read parser and durable route replay through
    // the public Database API. This is a separate directory because the
    // direct compaction fixture intentionally used no TRLMap witnesses.
    const std::filesystem::path database_dir = data_dir / "database";
    axiom::DatabaseConfig config;
    config.data_directory = database_dir.string();
    config.disable_wal = true;
    config.align_small_records = true;
    config.size_tiered = true;
    config.num_memtables = 1;
    config.adaptive_memtable_shards = false;
    config.max_memtable_size = 32u << 20;
    config.memtable_pipeline_budget_bytes = 128u << 20;
    config.memtable_expected_entry_bytes = kEncodedRecordSize;
    config.max_immutable_memtable_sets = 4;
    config.num_flush_threads = 1;
    config.num_flush_sort_threads = 1;
    config.num_compaction_threads = 1;
    config.merge_partitions = 1;
    config.malloc_trim_interval_ms = 0;
    {
        axiom::Database database(config);
        for (size_t i = 0; i < kRecords; ++i) {
            const auto db_key = KeyFor(i);
            const auto db_value = ValueFor(i);
            if (const std::error_code put_error = database.Put(
                    db_key.data(), db_key.size(), db_value.data(),
                    db_value.size())) {
                std::cerr << "database Put failed at " << i << ": "
                          << put_error.message() << '\n';
                return 1;
            }
        }
        database.ForceFlush();
        for (size_t i = 0; i < kRecords; i += kRecordsPerPage) {
            const auto db_key = KeyFor(i);
            const auto expected_value = ValueFor(i);
            std::vector<uint8_t> actual;
            std::error_code get_error;
            if (!database.Get(db_key.data(), db_key.size(), actual, get_error) ||
                get_error || !std::equal(
                    actual.begin(), actual.end(), expected_value.begin(),
                    expected_value.end())) {
                std::cerr << "live point read failed at " << i << ": "
                          << get_error.message() << '\n';
                return 1;
            }
        }
        database.Shutdown();
    }
    {
        axiom::Database reopened(config);
        for (size_t i = kRecordsPerPage - 1; i < kRecords;
             i += kRecordsPerPage) {
            const auto db_key = KeyFor(i);
            const auto expected_value = ValueFor(i);
            std::vector<uint8_t> actual;
            std::error_code get_error;
            if (!reopened.Get(db_key.data(), db_key.size(), actual, get_error) ||
                get_error || !std::equal(
                    actual.begin(), actual.end(), expected_value.begin(),
                    expected_value.end())) {
                std::cerr << "cold point read failed at " << i << ": "
                          << get_error.message() << '\n';
                return 1;
            }
        }
        reopened.Shutdown();
    }

    if (!CheckQueuedRangeOutput(data_dir / "queued-ranges")) return 1;
    std::cout << "page-aligned format test passed: records=" << kRecords
              << " records_per_page=" << kRecordsPerPage
              << " tail_bytes="
              << (kPageSize - kHeaderSize - kRecordsPerPage * kEncodedRecordSize)
              << '\n';
    return 0;
}
