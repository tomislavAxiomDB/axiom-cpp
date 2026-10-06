// A false-positive candidate is a point probe, even when its fence chunk
// contains many pages. Continuation pages belong only to a matching record.
#include "database.h"

#include <array>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <unistd.h>

namespace {
void Require(bool condition, const std::string& reason) {
    if (!condition) throw std::runtime_error(reason);
}
std::array<uint8_t, 8> Key(uint64_t ordinal) {
    std::array<uint8_t, 8> result{};
    for (size_t i = 0; i < result.size(); ++i) {
        result[result.size() - i - 1] = static_cast<uint8_t>(ordinal);
        ordinal >>= 8;
    }
    return result;
}
axiom::DatabaseConfig Config(const std::string& path, uint32_t format, bool aligned) {
    axiom::DatabaseConfig c;
    c.data_directory = path;
    c.disable_wal = true;
    c.record_format_version = format;
    c.size_tiered = true;
    c.fixed_run_size = true;
    c.align_small_records = aligned;
    c.chunk_num_pages = 1024;
    c.k_l0 = 16;
    c.k_general = 16;
    c.l0_max_generations = 16;
    c.num_memtables = 1;
    c.adaptive_memtable_shards = false;
    c.max_memtable_size = 1u << 20;
    c.memtable_pipeline_budget_bytes = 8u << 20;
    c.memtable_expected_entry_bytes = 160;
    c.max_immutable_memtable_sets = 2;
    c.delayed_write_bytes_per_sec = 0;
    c.num_flush_threads = 1;
    c.num_flush_sort_threads = 1;
    c.num_compaction_threads = 1;
    c.merge_partitions = 1;
    c.trlmap_bit_space_power = 12;
    c.trlmap_lookahead_bits = 8;
    c.malloc_trim_interval_ms = 0;
    c.page_cache_bytes = 0;
    // Force an absent key through the same on-disk candidate decoder as a
    // routing false positive, without relying on a probabilistic collision.
    c.trlmap_routed_reads = false;
    return c;
}
void Check(axiom::Database& db) {
    std::vector<uint8_t> value;
    std::error_code error;
    const auto missing = Key(1);
    const auto before = db.GetReadStats();
    Require(!db.Get(missing.data(), missing.size(), value, error) && !error,
            "missing key was found or failed");
    const auto after = db.GetReadStats();
    Require(after.bucket_probes - before.bucket_probes == 1,
            "fixture must probe exactly one physical run");
    const auto pages = after.page_reads - before.page_reads;
    Require(pages == 1, "false-positive candidate read " + std::to_string(pages) +
            " pages instead of its single selected page");
    for (uint64_t ordinal : {uint64_t{0}, uint64_t{2}, uint64_t{3998}}) {
        const auto key = Key(ordinal);
        const std::vector<uint8_t> expected(128, static_cast<uint8_t>(ordinal / 2));
        Require(db.Get(key.data(), key.size(), value, error) && !error && value == expected,
                "bounded candidate lookup lost a present key");
    }
}
} // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-get-probe-" + std::to_string(getpid()));
    try {
        for (uint32_t format : {axiom::kLegacyRecordFormat, axiom::kTypedRecordFormat}) {
            for (bool aligned : {false, true}) {
                const auto config = Config((root / (std::to_string(format) +
                    (aligned ? "-aligned" : "-unaligned"))).string(), format, aligned);
                {
                    axiom::Database db(config);
                    for (uint64_t i = 0; i < 2000; ++i) {
                        const auto key = Key(i * 2);
                        const std::vector<uint8_t> value(128, static_cast<uint8_t>(i));
                        const auto error = db.Put(key.data(), key.size(), value.data(), value.size());
                        if (error) throw std::system_error(error);
                    }
                    db.ForceFlush();
                    uint64_t sst_bytes = 0;
                    for (const auto& entry : std::filesystem::directory_iterator(config.data_directory))
                        if (entry.path().extension() == ".sst") sst_bytes += entry.file_size();
                    Require(sst_bytes > 32 * 4096, "fixture has too few pages to expose chunk scans");
                    Check(db);
                }
                axiom::Database reopened(config);
                Check(reopened);
            }
        }
        std::cout << "PASS bounded point candidates in both record formats and clean reopen\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
