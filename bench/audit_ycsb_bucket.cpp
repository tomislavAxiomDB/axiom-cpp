#include "bucket_metadata.h"
#include "sorted_run_reader.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

uint64_t FnvHash(uint64_t value) {
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    for (unsigned i = 0; i < 8; ++i) {
        hash ^= value & 0xffu;
        hash *= UINT64_C(1099511628211);
        value >>= 8;
    }
    return hash;
}

bool DecodeBigEndian(const std::vector<uint8_t>& bytes, uint64_t* out) {
    if (bytes.size() != sizeof(uint64_t)) return false;
    uint64_t value = 0;
    for (uint8_t byte : bytes) value = (value << 8) | byte;
    *out = value;
    return true;
}

bool ValidYcsbValue(const std::vector<uint8_t>& value) {
    if (value.size() != 134) return false;
    uint32_t name_length = 0;
    uint32_t payload_length = 0;
    std::memcpy(&name_length, value.data(), sizeof(name_length));
    std::memcpy(&payload_length, value.data() + 10, sizeof(payload_length));
    return name_length == 6 &&
           std::memcmp(value.data() + 4, "field0", 6) == 0 &&
           payload_length == 120;
}

void Sample(std::vector<uint64_t>* samples, uint64_t key) {
    if (samples->size() < 16) samples->push_back(key);
}

void PrintSamples(const char* label, const std::vector<uint64_t>& samples) {
    std::cout << label << '=';
    if (samples.empty()) {
        std::cout << "none";
    } else {
        for (size_t i = 0; i < samples.size(); ++i) {
            if (i) std::cout << ',';
            std::cout << "0x" << std::hex << std::setw(16) << std::setfill('0')
                      << samples[i] << std::dec;
        }
    }
    std::cout << '\n';
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 5) {
        std::cerr << "usage: " << argv[0]
                  << " DATA_DIRECTORY BUCKET_ID LOGICAL_FIRST LOGICAL_LAST\n";
        return 2;
    }

    const std::string data_directory = argv[1];
    const std::string bucket_id = argv[2];
    uint64_t logical_first = 0;
    uint64_t logical_last = 0;
    try {
        logical_first = std::stoull(argv[3]);
        logical_last = std::stoull(argv[4]);
    } catch (const std::exception& error) {
        std::cerr << "invalid logical range: " << error.what() << '\n';
        return 2;
    }
    if (logical_last < logical_first ||
        logical_last - logical_first == std::numeric_limits<uint64_t>::max()) {
        std::cerr << "invalid logical range\n";
        return 2;
    }

    axiom::BucketMetadata metadata;
    const std::error_code metadata_error =
        metadata.load_from_disk(data_directory, bucket_id);
    if (metadata_error) {
        std::cerr << "metadata load failed: " << metadata_error.message() << '\n';
        return 1;
    }

    std::vector<std::string> sst_paths;
    sst_paths.reserve(metadata.sstable_ids.size());
    uint64_t sst_bytes = 0;
    for (uint64_t id : metadata.sstable_ids) {
        char name[128];
        const int length = std::snprintf(name, sizeof(name), "%s-%04llx.sst",
                                         bucket_id.c_str(),
                                         static_cast<unsigned long long>(id));
        if (length <= 0 || static_cast<size_t>(length) >= sizeof(name)) {
            std::cerr << "SST path formatting failed\n";
            return 1;
        }
        const std::filesystem::path path =
            std::filesystem::path(data_directory) / name;
        std::error_code size_error;
        const uint64_t bytes = std::filesystem::file_size(path, size_error);
        if (size_error) {
            std::cerr << "SST stat failed path=" << path
                      << " error=" << size_error.message() << '\n';
            return 1;
        }
        sst_bytes += bytes;
        sst_paths.push_back(path.string());
    }

    const uint64_t expected_count = logical_last - logical_first + 1;
    std::vector<uint64_t> expected;
    expected.reserve(static_cast<size_t>(expected_count));
    for (uint64_t logical = logical_first;; ++logical) {
        expected.push_back(FnvHash(logical));
        if (logical == logical_last) break;
    }
    std::sort(expected.begin(), expected.end());

    axiom::SortedRunReader reader;
    const std::string vpmeta_path =
        (std::filesystem::path(data_directory) / (bucket_id + ".vpmeta")).string();
    if (!reader.Open(sst_paths, vpmeta_path, metadata.leading_partial,
                     0, false, nullptr)) {
        std::cerr << "sorted run open failed\n";
        return 1;
    }

    uint64_t records = 0;
    uint64_t matched = 0;
    uint64_t missing = 0;
    uint64_t unexpected = 0;
    uint64_t malformed_keys = 0;
    uint64_t malformed_values = 0;
    uint64_t unsorted = 0;
    uint64_t duplicate_keys = 0;
    uint64_t key_page_spans = 0;
    uint64_t value_page_spans = 0;
    uint64_t previous = 0;
    bool have_previous = false;
    size_t expected_index = 0;
    std::vector<uint64_t> missing_samples;
    std::vector<uint64_t> unexpected_samples;
    std::vector<uint64_t> malformed_value_samples;

    std::vector<uint8_t> key;
    std::vector<uint8_t> value;
    while (reader.Next(key, value)) {
        ++records;
        key_page_spans += reader.LastKeySpannedPages();
        value_page_spans += reader.LastValueSpannedPages();

        uint64_t physical = 0;
        if (!DecodeBigEndian(key, &physical)) {
            ++malformed_keys;
            continue;
        }
        if (have_previous) {
            if (physical < previous) ++unsorted;
            if (physical == previous) ++duplicate_keys;
        }
        previous = physical;
        have_previous = true;
        if (!ValidYcsbValue(value)) {
            ++malformed_values;
            Sample(&malformed_value_samples, physical);
        }

        while (expected_index < expected.size() &&
               expected[expected_index] < physical) {
            ++missing;
            Sample(&missing_samples, expected[expected_index]);
            ++expected_index;
        }
        if (expected_index < expected.size() &&
            expected[expected_index] == physical) {
            ++matched;
            ++expected_index;
        } else {
            ++unexpected;
            Sample(&unexpected_samples, physical);
        }
    }
    while (expected_index < expected.size()) {
        ++missing;
        Sample(&missing_samples, expected[expected_index]);
        ++expected_index;
    }
    reader.Close();

    std::cout << "bucket=" << bucket_id
              << " logical_range=" << logical_first << '-' << logical_last
              << " expected=" << expected_count
              << " ssts=" << metadata.sstable_ids.size()
              << " sst_bytes=" << sst_bytes
              << " chunks=" << metadata.chunks.size()
              << " vpmeta_bytes=" << metadata.valid_pages_bitmap.size()
              << " records=" << records
              << " matched=" << matched
              << " missing=" << missing
              << " unexpected=" << unexpected
              << " malformed_keys=" << malformed_keys
              << " malformed_values=" << malformed_values
              << " unsorted=" << unsorted
              << " duplicate_keys=" << duplicate_keys
              << " key_page_spans=" << key_page_spans
              << " value_page_spans=" << value_page_spans << '\n';
    PrintSamples("missing_samples", missing_samples);
    PrintSamples("unexpected_samples", unexpected_samples);
    PrintSamples("malformed_value_samples", malformed_value_samples);

    return missing == 0 && unexpected == 0 && malformed_keys == 0 &&
                   malformed_values == 0 && unsorted == 0 &&
                   duplicate_keys == 0 && records == expected_count
               ? 0
               : 1;
}
