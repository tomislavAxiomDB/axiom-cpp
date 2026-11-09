#include "database.h"
#include "file_number_allocator.h"
#include "flush_range_writer.h"
#include "flush.h"
#include "run_metadata_io.h"
#include "sorted_run_reader.h"
#include "trl_segment_io.h"
#include "version_group_seek.h"
#include "physical_run_files.h"

#include <array>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <unistd.h>

namespace axiom {
struct DatabaseSequenceReadTestPeer {
    static TRLMap* Routes(Database& db) { return db.trl_map_.get(); }
    static void Prepare(Database& db, FlushRangeWriteOptions& options, uint64_t maximum) {
        std::error_code error;
        options.file_number = db.file_numbers_->Allocate(error);
        if (error) throw std::system_error(error);
        options.bucket_id = db.bucket_id_allocator_->AllocateForL0(0, maximum, 0, 0, 1,
            db.config_.k_l0, db.config_.l0_max_generations, error, options.file_number);
        if (error) throw std::system_error(error);
        db.next_sequence_number_.store(maximum + 1);
        options.persist_witness = [&db](const std::string& segment, const uint64_t* hashes,
                                       size_t count, std::error_code& ec) {
            db.trl_map_->AppendHashesToSegment(hashes, count, segment);
            return WriteSstableTrlSegment(db.trl_map_.get(), db.config_.data_directory, segment, 3, ec);
        };
    }
    static void Publish(Database& db, BucketMetadata metadata) {
        std::error_code error;
        if (!WriteRunMetaFilesAtomic(db.config_.data_directory, metadata.bucket_id, metadata, error))
            throw std::system_error(error);
        const auto id = static_cast<uint32_t>(metadata.bucket_number);
        {
            Database::MetadataWriteGuard lock(db);
            db.PublishBucketMetadataLocked(static_cast<uint16_t>(id), std::move(metadata));
        }
        db.bucket_id_allocator_->NotifyL0Complete(id);
    }
};
} // namespace axiom

namespace {
void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
const uint8_t* Bytes(const std::string& value) {
    return reinterpret_cast<const uint8_t*>(value.data());
}
struct Record { std::string value; axiom::RecordType type; };
using Model = std::map<std::string, std::map<uint64_t, Record>>;
axiom::DatabaseConfig Config(const std::string& directory) {
    axiom::DatabaseConfig c;
    c.data_directory = directory;
    c.disable_wal = true;
    c.size_tiered = true;
    c.fixed_run_size = true;
    c.num_memtables = 1;
    c.adaptive_memtable_shards = false;
    c.max_memtable_size = 256u << 10;
    c.memtable_pipeline_budget_bytes = 8u << 20;
    c.memtable_expected_entry_bytes = 64;
    c.num_flush_threads = 1;
    c.num_flush_sort_threads = 1;
    c.num_compaction_threads = 1;
    c.k_l0 = 16;
    c.k_general = 16;
    c.l0_max_generations = 4;
    c.trlmap_bit_space_power = 12;
    c.trlmap_lookahead_bits = 8;
    c.delayed_write_bytes_per_sec = 0;
    c.malloc_trim_interval_ms = 0;
    // The fixture installs its physical format directly, before the normal
    // history-producing flush is enabled. Recovery replays its exact witnesses.
    c.trlmap_routed_reads = false;
    return c;
}
void CheckReads(axiom::Database& db, const Model& model) {
    for (const auto& [key, versions] : model) {
        const auto& [expected_sequence, expected] = *versions.rbegin();
        std::vector<uint8_t> value;
        uint64_t sequence;
        std::error_code error;
        const bool found = db.GetWithSeq(Bytes(key), key.size(), value, sequence, error);
        Require(!error && found == !axiom::IsDeletion(expected.type) && sequence == expected_sequence &&
                value == std::vector<uint8_t>(expected.value.begin(), expected.value.end()),
                "Get skipped the newest member of a multi-page version group");
        axiom::Database::ScanBuffer rows;
        Require(db.Scan(Bytes(key), key.size(), model.size(), rows, error) && !error,
                "Scan failed at a version-group boundary");
        size_t index = 0;
        for (auto next = model.lower_bound(key); next != model.end(); ++next) {
            const auto& current = next->second.rbegin()->second;
            if (axiom::IsDeletion(current.type)) continue;
            Require(index < rows.entries.size() && rows.entries[index].key_len == next->first.size() &&
                    rows.entries[index].value_len == current.value.size() &&
                    (next->first.empty() || std::memcmp(rows.Key(index), next->first.data(), next->first.size()) == 0) &&
                    (current.value.empty() || std::memcmp(rows.Value(index), current.value.data(), current.value.size()) == 0),
                    "Scan lost or resurrected a version-group value");
            ++index;
        }
        Require(index == rows.entries.size(), "Scan emitted duplicate history");
    }
    auto iterator = db.NewIterator();
    iterator->SeekToLast();
    for (auto it = model.rbegin(); it != model.rend(); ++it) {
        const auto& expected = it->second.rbegin()->second;
        if (axiom::IsDeletion(expected.type)) continue;
        Require(iterator->Valid() && iterator->key().ToString() == it->first &&
                iterator->value().ToString() == expected.value,
                "reverse iterator lost a cross-page/SST version group");
        iterator->Prev();
    }
    Require(!iterator->Valid() && iterator->status().ok(), "reverse version-group end mismatch");
}
void CheckStream(const std::vector<std::string>& paths, const Model& model,
                 const std::vector<uint64_t>& boundaries, bool borrowed) {
    axiom::SortedRunReader reader;
    Require(reader.Open(paths, "unused.vpmeta", false, 0, false, nullptr, 4096, nullptr,
                        axiom::kTypedRecordFormat, 0, 0, axiom::kChecksummedPageFormat,
                        axiom::kXxh3PageChecksum), "cannot open version stream");
    std::vector<uint8_t> key, value;
    for (const auto& [expected_key, versions] : model) {
        std::set<uint64_t, std::greater<uint64_t>> wanted{versions.rbegin()->first};
        for (uint64_t bound : boundaries) {
            auto item = versions.lower_bound(bound);
            if (item != versions.begin()) wanted.insert(std::prev(item)->first);
        }
        for (uint64_t sequence : wanted) {
            axiom::SortedRunReader::RecordView view;
            bool read;
            if (borrowed) read = reader.NextView(view, key, value);
            else {
                read = reader.Next(key, value);
                view.key_data = key.data(); view.key_size = key.size();
                view.value_data = value.data(); view.value_size = value.size();
                view.sequence = reader.LastSequence(); view.type = reader.LastType();
            }
            const auto& expected = versions.at(sequence);
            Require(read && view.key_size == expected_key.size() && view.value_size == expected.value.size() &&
                    view.sequence == sequence && view.type == expected.type &&
                    (expected_key.empty() || std::memcmp(view.key_data, expected_key.data(), expected_key.size()) == 0) &&
                    (expected.value.empty() || std::memcmp(view.value_data, expected.value.data(), expected.value.size()) == 0),
                    "stream lost or reordered retained versions across pages/SSTs");
        }
    }
    Require(!reader.Next(key, value) && !reader.Status(), "stream has extra or malformed history");
}
void Exercise(const std::string& directory, bool aligned, bool across_ssts,
              bool engine_flush = false) {
    const auto config = Config(directory);
    Model model;
    std::vector<uint64_t> boundaries;
    const size_t versions_per_key = across_ssts ? 7 : 40;
    const std::vector<std::string> keys = across_ssts ? std::vector<std::string>{"largekey"} :
        std::vector<std::string>{"", "abcdefgh", std::string(5000, 'g'), "z"};
    for (uint64_t i = 1; i <= keys.size() * 100; ++i)
        if (across_ssts || i % 2 == 0) boundaries.push_back(i);
    const axiom::VersionRetention retention(boundaries);
    axiom::Memtable first(2u << 20), second(2u << 20);
    axiom::Memtable* tables[]{&first, &second};
    for (size_t group = 0; group < keys.size(); ++group) {
        for (size_t i = 0; i < versions_per_key; ++i) {
            const uint64_t sequence = group * 100 + i;
            const auto type = !across_ssts && (i % 11 == 0 || (group == 1 && i == 39)) ?
                axiom::RecordType::kDelete : axiom::RecordType::kPut;
            const size_t length = axiom::IsDeletion(type) ? 0 :
                across_ssts ? (12u << 20) : 1000 + i % 3 * 2048;
            Record record{std::string(length, static_cast<char>(sequence)), type};
            Require(tables[i % 2]->Put(Bytes(keys[group]), keys[group].size(), Bytes(record.value),
                    record.value.size(), sequence, type) == axiom::Memtable::PutResult::kInserted,
                    "cannot construct retained history fixture");
            model[keys[group]].emplace(sequence, std::move(record));
        }
    }
    const uint64_t maximum = (keys.size() - 1) * 100 + versions_per_key - 1;
    std::vector<axiom::MemtableSnapshot> snapshots;
    std::vector<axiom::FlushSnapshotRange> ranges;
    for (auto* table : tables) {
        snapshots.push_back(table->SnapshotSortedWithHistory(retention));
        ranges.push_back({0, snapshots.back().size()});
    }
    std::vector<uint64_t> hashes(keys.size(), UINT64_MAX);
    std::vector<std::string> paths;
    {
        axiom::Database db(config);
        axiom::FlushRangeWriteOptions options;
        options.snapshots = &snapshots;
        options.ranges = &ranges;
        options.data_directory = directory;
        options.sstable_id_limit = 8;
        options.pages_before_flush = 16;
        options.chunk_num_pages = 2;
        options.align_small_records = aligned;
        options.record_format = axiom::kTypedRecordFormat;
        options.record_max_seq = maximum;
        options.retention = &retention;
        options.hashes = hashes.data();
        options.hash_capacity = hashes.size();
        axiom::DatabaseSequenceReadTestPeer::Prepare(db, options, maximum);
        axiom::FlushRangeWriteResult output;
        std::error_code error;
        if (engine_flush) {
            const auto before = axiom::GetFlushProfileStats();
            auto metadata = axiom::FlushMemtables({&first, &second}, options.bucket_id,
                directory, 16, 2, 3, axiom::DatabaseSequenceReadTestPeer::Routes(db), error,
                nullptr, aligned, 0, axiom::kTypedRecordFormat, options.file_number, &retention);
            Require(metadata && !error, "serial engine history flush failed");
            output.metadata = std::move(*metadata);
            Require(axiom::GetFlushProfileStats().records_emitted - before.records_emitted > keys.size(),
                    "serial engine flush dropped retained history");
        } else {
            Require(axiom::WriteFlushRange(options, &output, error) && !error,
                    "retained version-group flush failed");
            Require(output.hash_count == keys.size() && output.telemetry.records > output.hash_count,
                    "history multiplied routes");
            for (size_t i = 0; i < keys.size(); ++i)
                Require(hashes[i] == XXH3_64bits(keys[i].data(), keys[i].size()),
                        "version group changed the unique-key witness order");
        }
        Require(output.metadata.has_multi_versions && output.metadata.chunks.size() > 2,
                "history flag missing or records did not cross chunks");
        if (across_ssts) Require(output.metadata.sstable_ids.size() > 1,
                                "version group did not span physical SSTs");
        for (uint64_t id : output.metadata.sstable_ids)
            paths.push_back(axiom::SstablePath(directory, options.bucket_id, id, options.file_number));
        CheckStream(paths, model, boundaries, false);
        CheckStream(paths, model, boundaries, true);
        axiom::DatabaseSequenceReadTestPeer::Publish(db, std::move(output.metadata));
        CheckReads(db, model);
    }
    axiom::Database reopened(config);
    CheckReads(reopened, model);
}
void PageHeaders() {
    std::array<uint8_t, 2> page{};
    for (uint16_t offset : {uint16_t{2}, uint16_t{4095}}) {
        axiom::WriteRecordPageHeader(page.data(), offset, false);
        Require(axiom::RecordPageOffset(page.data(), axiom::kLegacyRecordFormat) == offset &&
                !axiom::RecordPageContinuesGroup(page.data(), axiom::kTypedRecordFormat),
                "ordinary page header changed");
        axiom::WriteRecordPageHeader(page.data(), offset, true);
        Require(axiom::RecordPageOffset(page.data(), axiom::kTypedRecordFormat) == offset &&
                axiom::RecordPageContinuesGroup(page.data(), axiom::kTypedRecordFormat) &&
                axiom::RecordPageOffset(page.data(), axiom::kLegacyRecordFormat) == 4096,
                "typed group header was accepted as a legacy offset");
    }
    for (uint16_t invalid : {uint16_t{1}, uint16_t{0x8000}, uint16_t{0x9002}}) {
        page[0] = static_cast<uint8_t>(invalid >> 8);
        page[1] = static_cast<uint8_t>(invalid);
        Require(axiom::RecordPageOffset(page.data(), axiom::kTypedRecordFormat) == 4096,
                "malformed page header was accepted");
    }
}
void VersionSeekWork() {
    // Real page headers and the production bitmap traversal, with one reusable
    // read buffer. Long version groups must not require one read per version
    // page. Exercise holes, unpublished chunks, and a nonzero first page too.
    constexpr size_t pages = 1024, first = 17, last = 991;
    for (bool gaps : {false, true}) {
        axiom::BucketMetadata metadata;
        metadata.record_format = axiom::kTypedRecordFormat;
        metadata.page_format = axiom::kChecksummedPageFormat;
        metadata.valid_pages_bitmap.assign(pages / 8, 0xff);
        if (gaps) {
            for (size_t i = 0; i < pages; ++i)
                if (i < first || (i > first && i < last && i % 7 == 0))
                    metadata.valid_pages_bitmap[i / 8] &= static_cast<uint8_t>(~(1u << (i % 8)));
            axiom::ChunkEntry a, b;
            a.start_page_index = first; a.end_page_index = 400;
            b.start_page_index = 420; b.end_page_index = pages;
            metadata.chunks = {a, b};
        }
        std::array<uint8_t, 4096> buffer{};
        size_t reads = 0, loaded = SIZE_MAX, failed_page = SIZE_MAX;
        const auto read = [&](size_t page, bool valid) -> const uint8_t* {
            Require(page < pages && (!valid || (metadata.is_page_valid(page) &&
                    (metadata.chunks.empty() || metadata.chunk_for_page(page)))),
                    "version seek read an unpublished or overflow-only entry page");
            ++reads;
            if (page == failed_page) return nullptr;
            buffer.fill(0); loaded = page;
            axiom::WriteRecordPageHeader(buffer.data(), 2, page > first && page <= last);
            buffer[2] = 2; // typed internal-key length: one key byte plus tag
            buffer[3] = page < first ? 'a' : page <= last ? 'm' : 'z';
            return buffer.data();
        };
        const uint8_t key = 'm';
        for (size_t candidate = first; candidate <= last; ++candidate) {
            if (!metadata.is_page_valid(candidate) ||
                (!metadata.chunks.empty() && !metadata.chunk_for_page(candidate))) continue;
            const size_t original = candidate;
            size_t result = candidate;
            reads = 0;
            Require(axiom::RewindVersionGroup(metadata, &key, 1, result, read) &&
                    result == first && loaded == first,
                    "version seek lost the first page or left the wrong buffer loaded");
            size_t bits = 0;
            for (size_t distance = original - first + 1; distance; distance >>= 1) ++bits;
            Require(reads <= 2 * bits + 4, "version seek still walks the whole history");
        }
        size_t candidate = last + 1;
        reads = 0;
        Require(axiom::RewindVersionGroup(metadata, &key, 1, candidate, read) &&
                candidate == last + 1 && reads == 1, "ordinary page seek added extra reads");
        candidate = last;
        failed_page = last;
        Require(!axiom::RewindVersionGroup(metadata, &key, 1, candidate, read),
                "version seek hid a page-read failure");
        failed_page = first;
        candidate = last;
        Require(!axiom::RewindVersionGroup(metadata, &key, 1, candidate, read),
                "version seek hid a group-boundary read failure");
    }
}
} // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-version-groups-" + std::to_string(getpid()));
    try {
        PageHeaders();
        VersionSeekWork();
        Exercise((root / "unaligned").string(), false, false);
        Exercise((root / "aligned").string(), true, false);
        Exercise((root / "sst-boundary").string(), false, true);
        Exercise((root / "engine-unaligned").string(), false, false, true);
        Exercise((root / "engine-aligned").string(), true, false, true);
        Exercise((root / "engine-sst-boundary").string(), false, true, true);
        std::cout << "PASS retained version groups: pages, chunks, SSTs, routes, Get, Scan and reopen\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
