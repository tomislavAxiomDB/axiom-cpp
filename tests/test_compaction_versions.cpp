#include "bucket_id_allocator.h"
#include "compaction.h"
#include "flush.h"
#include "physical_run_files.h"
#include "sorted_run_reader.h"

#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <unistd.h>

namespace {
using Bytes = std::vector<uint8_t>;
struct Record { Bytes value; axiom::RecordType type; };
using Model = std::map<Bytes, std::map<uint64_t, Record>>;
void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
std::vector<std::string> Paths(const std::string& directory, const axiom::BucketMetadata& md) {
    std::vector<std::string> paths;
    for (uint64_t id : md.sstable_ids)
        paths.push_back(axiom::SstablePath(directory, md.bucket_id, id, md.file_number));
    return paths;
}
void Check(const std::string& directory, const axiom::BucketMetadata& metadata,
           const Model& model, const std::vector<uint64_t>& bounds,
           bool reclaim, const std::map<Bytes, uint64_t>& ranges) {
    axiom::BucketMetadata loaded;
    Require(!loaded.load_from_disk(directory, metadata.bucket_id), "cannot reload compacted history");
    Require(loaded.has_multi_versions == metadata.has_multi_versions,
            "compaction did not persist its history flag");
    axiom::SortedRunReader reader;
    Require(reader.Open(Paths(directory, loaded), directory + "/" + loaded.bucket_id + ".vpmeta",
                        false, 0, false), "cannot open compacted history");
    Bytes key, value;
    size_t count = 0;
    for (const auto& [expected_key, records] : model) {
        const auto latest = records.rbegin();
        const auto marker = ranges.find(expected_key);
        if (reclaim && (axiom::IsDeletion(latest->second.type) ||
            (marker != ranges.end() && marker->second > latest->first))) continue;
        std::set<uint64_t, std::greater<uint64_t>> wanted{latest->first};
        for (uint64_t bound : bounds) {
            auto before = records.lower_bound(bound);
            if (before != records.begin()) wanted.insert(std::prev(before)->first);
        }
        for (uint64_t sequence : wanted) {
            const auto& record = records.at(sequence);
            Require(reader.Next(key, value) && key == expected_key && value == record.value &&
                reader.LastSequence() == sequence && reader.LastType() == record.type,
                "compaction lost, resurrected or reordered a required snapshot version");
            ++count;
        }
    }
    Require(!reader.Next(key, value) && !reader.Status(), "compaction retained unneeded history");
    Require(reclaim ? !loaded.has_multi_versions : loaded.has_multi_versions,
            "compaction history shape did not match live readers");
    if (reclaim) Require(!loaded.range_tombstones, "eligible final range markers were not reclaimed");
    Require(count != 0, "fixture unexpectedly has no surviving values");
}
axiom::BucketMetadata Compact(const std::string& directory,
    const std::vector<std::string>& inputs, axiom::BucketIdAllocator& allocator,
    const axiom::VersionRetention* retention, size_t partitions, bool aligned) {
    std::error_code error;
    auto output = axiom::CompactRuns(directory, inputs, &allocator,
        16, 1, 3, aligned, nullptr, error,
        -1, 0, nullptr, -1, -1, nullptr, static_cast<int>(partitions), nullptr,
        {}, {}, nullptr, nullptr, 0, nullptr, nullptr, nullptr,
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        false, nullptr, false, UINT64_MAX, nullptr, retention);
    Require(output && !error, "history compaction failed");
    return std::move(*output);
}
void Exercise(const std::string& directory, bool aligned, size_t partitions, bool large) {
    std::filesystem::create_directories(directory);
    axiom::BucketIdAllocator allocator(directory, 31);
    std::error_code error;
    Require(allocator.Load(error) && !error, "cannot load fixture allocator");
    Model model;
    std::map<Bytes, uint64_t> ranges;
    std::vector<uint64_t> all_bounds, selected_bounds;
    const size_t keys = large ? 2 : 24;
    const size_t versions = large ? 7 : 10;
    for (size_t k = 0; k < keys; ++k) {
        Bytes key = k == 0 && !large ? Bytes{} : Bytes{static_cast<uint8_t>('a' + k)};
        if (!large && k == 17) key.resize(5000, 'r');
        for (size_t v = 0; v < versions; ++v) {
            const uint64_t sequence = k * 100 + v * 10 + 1;
            const bool deleted = !large && (v == 3 || (k % 3 == 0 && v + 1 == versions));
            const size_t bytes = deleted ? 0 : large && k == 0 ? (12u << 20) : 1000 + v * 513;
            model[key].emplace(sequence, Record{Bytes(bytes, static_cast<uint8_t>(sequence)),
                deleted ? axiom::RecordType::kDelete : axiom::RecordType::kPut});
            all_bounds.push_back(sequence + 1);
            if (large || v == 2 || v == 3 || v == 7) selected_bounds.push_back(sequence + 1);
        }
        if (!large && k % 4 == 1) ranges.emplace(key, k * 100 + 99);
    }
    const axiom::VersionRetention keep_all(all_bounds), selected(selected_bounds);
    std::vector<std::string> inputs;
    for (size_t source = 0; source < 3; ++source) {
        axiom::Memtable table(4u << 20);
        std::vector<Bytes> ends;
        axiom::RangeTombstoneViews markers;
        if (source == 0) {
            ends.reserve(ranges.size());
            for (const auto& [key, sequence] : ranges) {
                ends.push_back(key);
                ends.back().push_back(0);
                markers.push_back({axiom::Slice(key.data(), key.size()),
                    axiom::Slice(ends.back().data(), ends.back().size()), sequence});
            }
            Require(table.PrepareRangeTombstones(markers).ok(), "cannot prepare range fixture");
        }
        for (const auto& [key, records] : model) {
            size_t ordinal = 0;
            for (const auto& [sequence, record] : records) {
                const size_t owner = large ? 0 : ordinal % 3;
                // Duplicate one exact record across runs to test equal-sequence
                // contributor retirement without emitting a duplicate version.
                if (owner == source || (source == 1 && ordinal == 0))
                    Require(table.Put(key.data(), key.size(), record.value.data(), record.value.size(),
                        sequence, record.type) == axiom::Memtable::PutResult::kInserted,
                        "cannot prepare point fixture");
                ++ordinal;
            }
        }
        if (!table.GetSequenceRange()) continue;
        const auto id = allocator.AllocateBucket(error);
        Require(!error && !id.empty(), "cannot allocate input run");
        auto md = axiom::FlushMemtables({&table}, id, directory, 16, 1, 3,
            nullptr, error, nullptr, aligned, 0, axiom::kTypedRecordFormat, 0, &keep_all);
        Require(md && !error, "cannot flush input history");
        Require(allocator.RegisterCompactedRun(allocator.ParseBucketId(id), md->record_base_seq,
            md->record_max_seq, error) && !error, "cannot register input history");
        inputs.push_back(id);
    }
    auto output = Compact(directory, inputs, allocator, &selected, partitions, aligned);
    if (large) Require(output.sstable_ids.size() > 1, "large group did not cross output SSTs");
    Check(directory, output, model, selected_bounds, false, ranges);
    // Reader release removes the retention requirement. A second eligible
    // compaction must physically discard obsolete versions and deleted keys.
    output = Compact(directory, {output.bucket_id}, allocator, nullptr, partitions, aligned);
    Check(directory, output, model, {}, true, ranges);
}
} // namespace
int main() {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-compaction-versions-" + std::to_string(getpid()));
    try {
        Exercise((root / "serial").string(), false, 1, false);
        Exercise((root / "partitioned").string(), true, 4, false);
        Exercise((root / "large-group").string(), false, 4, true);
        std::cout << "PASS selective compaction history and reclamation after reader release\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
