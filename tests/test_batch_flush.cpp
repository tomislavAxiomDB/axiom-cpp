#include "flush.h"
#include "flush_sort_executor.h"
#include "sorted_run_reader.h"
#include "trl_map.h"

#include <array>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <vector>
#include <unistd.h>

namespace {
constexpr size_t kKeys = 70001;
constexpr uint64_t kBatchBase = uint64_t{1} << 40;
void Require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}
std::array<uint8_t, 8> Key(uint64_t value) {
    std::array<uint8_t, 8> result{};
    for (size_t i = 0; i < result.size(); ++i) {
        result[result.size() - 1 - i] = static_cast<uint8_t>(value);
        value >>= 8;
    }
    return result;
}
std::string Segment(uint64_t id) {
    std::ostringstream out;
    out << "bucket-0-" << std::hex << std::setfill('0') << std::setw(4) << id << ".sst";
    return out.str();
}
void CheckFlush(const std::filesystem::path& directory, size_t workers,
                const std::vector<axiom::Memtable*>& tables, bool history = false) {
    std::filesystem::create_directories(directory);
    axiom::FlushSortExecutor executor(workers);
    axiom::TRLMap routes(1u << 17, 16, 8);
    std::error_code error;
    const axiom::VersionRetention retention({kBatchBase, kBatchBase + kKeys});
    const auto metadata = axiom::FlushMemtables(tables, "bucket-0", directory.string(),
        16, 16, 3, &routes, error, &executor, false, 0, axiom::kTypedRecordFormat,
        0, history ? &retention : nullptr);
    Require(metadata && !error, "batch flush failed");
    Require(metadata->sstable_ids.size() == workers,
            "fixture did not exercise the requested serial/parallel producer");
    Require(metadata->record_base_seq == 100 &&
            metadata->record_max_seq >= kBatchBase + kKeys,
            "flush metadata used relative sequences");
    axiom::BucketMetadata loaded;
    Require(!loaded.load_from_disk(directory.string(), "bucket-0") &&
            loaded.record_base_seq == metadata->record_base_seq &&
            loaded.record_max_seq == metadata->record_max_seq &&
            loaded.has_multi_versions == static_cast<uint32_t>(history),
            "reloaded flush metadata lost absolute sequence bounds");
    Require(loaded.range_tombstones && loaded.range_tombstones->count() == 2,
            "flush or recovery lost range ownership");
    std::vector<std::string> paths;
    for (uint64_t id : metadata->sstable_ids) paths.push_back((directory / Segment(id)).string());
    axiom::SortedRunReader reader;
    Require(reader.Open(paths, (directory / "bucket-0.vpmeta").string(), false, 0, false),
            "cannot reopen batch flush output");
    std::vector<uint8_t> key, value;
    for (size_t i = 0; i < kKeys; ++i) {
        const auto expected_key = Key(i);
        Require(reader.Next(key, value) &&
                key == std::vector<uint8_t>(expected_key.begin(), expected_key.end()),
                "batch flush lost or reordered a key");
        const bool later_point = i % 7 == 0;
        const bool deleted = !later_point && i % 5 == 0;
        const uint64_t expected_sequence = kBatchBase + i + (later_point ? kKeys : 0);
        Require(reader.LastSequence() == expected_sequence,
                "batch flush chose a winner using relative sequences");
        Require(reader.LastType() == (deleted ? axiom::RecordType::kDelete : axiom::RecordType::kPut),
                "batch flush changed the winning record type");
        const std::vector<uint8_t> expected_value = deleted ? std::vector<uint8_t>{}
            : std::vector<uint8_t>{static_cast<uint8_t>(later_point ? 'p' : 'b')};
        Require(value == expected_value, "batch flush changed the winning value");
        const auto covering = loaded.range_tombstones->index().CoveringSequence(
            axiom::Slice(expected_key.data(), expected_key.size()));
        const uint64_t expected_range = kBatchBase +
            (i < kKeys / 2 ? 2 * kKeys / 3 : kKeys / 3);
        Require(covering == expected_range, "flushed range used relative sequence or wrong endpoint");
        if (history) {
            if (later_point) {
                Require(reader.Next(key, value) &&
                    key == std::vector<uint8_t>(expected_key.begin(), expected_key.end()) &&
                    reader.LastSequence() == kBatchBase + i &&
                    reader.LastType() == (i % 5 == 0 ? axiom::RecordType::kDelete : axiom::RecordType::kPut) &&
                    value == (i % 5 == 0 ? std::vector<uint8_t>{} : std::vector<uint8_t>{'b'}),
                    "history flush lost the batch snapshot version");
            }
            Require(reader.Next(key, value) &&
                key == std::vector<uint8_t>(expected_key.begin(), expected_key.end()) &&
                reader.LastSequence() == 100 + i && reader.LastType() == axiom::RecordType::kPut &&
                value == std::vector<uint8_t>{'o'}, "history flush lost the older snapshot version");
        }
    }
    Require(!reader.Next(key, value) && !reader.Status(), "extra or malformed batch flush output");
}

void CheckRangeOnly(const std::filesystem::path& directory) {
    std::filesystem::create_directories(directory);
    axiom::Memtable table(1u << 20, 32, 2u << 20);
    const axiom::RangeTombstoneViews markers{{"", "z", 1}, {"", "m", 3}};
    Require(table.PrepareRangeTombstones(markers).ok(), "cannot prepare range-only image");
    table.SetSequenceBaseForPublication(1000);
    Require(table.GetSequenceRange() == std::make_optional(std::make_pair(uint64_t{1001}, uint64_t{1003})) &&
            table.GetEntryCount() == 0, "marker-only clock or point occupancy is wrong");
    Require(table.GetMemoryUsage().BudgetedBytes() <= (2u << 20) &&
            table.GetMemoryUsage().range_tombstones != 0 && table.RangeWorkspaceBytes() != 0,
            "range-only image escaped generation accounting");
    Require(table.CoveringRangeSequence("a", 1003) == uint64_t{1001} &&
            table.CoveringRangeSequence("a", 1004) == uint64_t{1003},
            "range publication base changed exclusive read bounds");
    std::error_code error;
    const auto md = axiom::FlushMemtables({&table}, "bucket-0", directory.string(),
        16, 16, 3, nullptr, error, nullptr, false, 0, axiom::kTypedRecordFormat);
    Require(md && !error && md->sstable_ids.empty() && md->chunks.empty() && md->range_tombstones,
            "range-only flush created point data or lost coverage");
    axiom::BucketMetadata loaded;
    Require(!loaded.load_from_disk(directory.string(), "bucket-0") &&
            loaded.range_tombstones && loaded.range_tombstones->index().Covers("a", 1002),
            "range-only flush did not reopen");
    for (const auto& entry : std::filesystem::directory_iterator(directory))
        Require(entry.path().extension() != ".sst" && entry.path().extension() != ".trl",
                "range-only flush allocated a point file or route witness");
    table.PrepareForPool();
    Require(table.RangeTombstones().empty() && table.RangeWorkspaceBytes() == 0 &&
            !table.GetSequenceRange(), "pooled memtable retained old coverage");
    table.Reset(1u << 20, 32, 2u << 20);
    Require(table.PrepareRangeTombstones(markers).ok(), "reused range owner failed");
    table.Reset(1u << 20, 32, 2u << 20);
    Require(table.RangeTombstones().empty(), "Reset retained old ranges");
    axiom::Memtable tiny(1024);
    const std::string long_end(8192, 'z');
    const axiom::RangeTombstoneViews oversized{{"", long_end, 1}};
    Require(!tiny.PrepareRangeTombstones(oversized).ok() && !tiny.GetSequenceRange(),
            "range memory rejection changed visible state");
}
} // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-batch-flush-" + std::to_string(getpid()));
    try {
        std::vector<std::unique_ptr<axiom::Memtable>> owned;
        std::vector<axiom::Memtable*> tables;
        for (unsigned i = 0; i < 3; ++i) {
            owned.push_back(std::make_unique<axiom::Memtable>(8u << 20, 32));
            tables.push_back(owned.back().get());
        }
        const auto half = Key(kKeys / 2);
        const axiom::RangeTombstoneViews markers{
            {"", "z", kKeys / 3},
            {"", axiom::Slice(half.data(), half.size()), 2 * kKeys / 3}};
        Require(tables[1]->PrepareRangeTombstones(markers).ok(), "batch range preparation failed");
        const uint8_t old_value = 'o', batch_value = 'b', later_value = 'p';
        for (size_t i = kKeys; i-- > 0;) {
            const auto key = Key(i);
            Require(tables[0]->Put(key.data(), key.size(), &old_value, 1, 100 + i) ==
                    axiom::Memtable::PutResult::kInserted, "ordinary fixture filled");
            const bool deleted = i % 5 == 0;
            Require(tables[1]->Put(key.data(), key.size(), deleted ? nullptr : &batch_value,
                    deleted ? 0 : 1, i, deleted ? axiom::RecordType::kDelete : axiom::RecordType::kPut) ==
                    axiom::Memtable::PutResult::kInserted, "batch fixture filled");
            if (i % 7 == 0)
                Require(tables[2]->Put(key.data(), key.size(), &later_value, 1, kBatchBase + kKeys + i) ==
                        axiom::Memtable::PutResult::kInserted, "later point fixture filled");
        }
        // The private image uses small relative ordinals that would lose to
        // the older ordinary records if any merge cursor omitted this base.
        tables[1]->SetSequenceBaseForPublication(kBatchBase);
        CheckFlush(root / "serial", 1, tables);
        CheckFlush(root / "parallel", 2, tables);
        CheckFlush(root / "history-serial", 1, tables, true);
        CheckFlush(root / "history-two-lanes", 2, tables, true);
        CheckFlush(root / "history-four-lanes", 4, tables, true);
        CheckRangeOnly(root / "range-only");
        std::cout << "PASS absolute batch sequences and range markers through serial/parallel flush and reopen\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
