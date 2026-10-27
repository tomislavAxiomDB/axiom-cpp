#include "bucket_id_allocator.h"
#include "compaction.h"
#include "flush.h"
#include "physical_run_files.h"
#include "sorted_run_reader.h"
#include "merge_operator_registry.h"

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
class Append final : public axiom::MergeOperator {
public:
    const char* Name() const override { return "test.append.v1"; }
    axiom::Status PartialMerge(axiom::Slice, axiom::Slice a, axiom::Slice b, Bytes* out) const override {
        if (!a.empty()) out->insert(out->end(), a.data(), a.data() + a.size());
        if (!b.empty()) out->insert(out->end(), b.data(), b.data() + b.size());
        return {};
    }
    axiom::Status FullMerge(axiom::Slice key, const axiom::Slice* base, axiom::Slice operand, Bytes* out) const override {
        if (key.size() == 1 && key.data()[0] == 1) return axiom::Status::Corruption("test refusal");
        if (key.size() == 1 && key.data()[0] == 2) { out->resize(1000, 'e'); return {}; }
        return PartialMerge(key, base ? *base : axiom::Slice{}, operand, out);
    }
};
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
    const axiom::VersionRetention* retention, size_t partitions, bool aligned,
    const axiom::MergeOperatorRegistry* merge_operators = nullptr, uint64_t safe_before = UINT64_MAX) {
    std::error_code error;
    auto output = axiom::CompactRuns(directory, inputs, &allocator,
        16, 1, 3, aligned, nullptr, error,
        -1, 0, nullptr, -1, -1, nullptr, static_cast<int>(partitions), nullptr,
        {}, {}, nullptr, nullptr, 0, nullptr, nullptr, nullptr,
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        false, nullptr, false, safe_before, nullptr, retention, merge_operators);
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
void MergeChains(const std::string& directory, size_t partitions) {
    std::filesystem::create_directories(directory);
    axiom::BucketIdAllocator allocator(directory, 31);
    std::error_code error;
    Require(allocator.Load(error) && !error, "cannot open merge fixture allocator");
    std::vector<std::string> inputs;
    for (uint64_t source = 0; source < 2; ++source) {
        axiom::Memtable table(4u << 20, 128, 4u << 20);
        for (uint8_t k = 0; k < 32; ++k) {
            const Bytes key = k == 0 ? Bytes{} : Bytes{k};
            const Bytes base = source == 1 && k % 2 ? Bytes{} : Bytes{'b'};
            const auto type = source == 1 && k % 2 ? axiom::RecordType::kDelete : axiom::RecordType::kPut;
            Require(table.Put(key.data(), key.size(), base.data(), base.size(), 1 + source * 2, type) ==
                    axiom::Memtable::PutResult::kInserted, "cannot prepare merge base");
            const Bytes operand = k == 0 ? Bytes{} : Bytes{static_cast<uint8_t>('x' + source)};
            Require(table.Put(key.data(), key.size(), operand.data(), operand.size(), 2 + source * 2,
                    axiom::RecordType::kMerge) == axiom::Memtable::PutResult::kInserted,
                    "cannot prepare deferred operand");
        }
        const auto id = allocator.AllocateBucket(error);
        auto md = axiom::FlushMemtables({&table}, id, directory, 16, 1, 3,
            nullptr, error, nullptr, true, 0, axiom::kTypedRecordFormat);
        Require(md && !error && md->has_multi_versions && md->has_merge_operands,
            "no-snapshot flush discarded a deferred base");
        Require(allocator.RegisterCompactedRun(allocator.ParseBucketId(id), md->record_base_seq,
            md->record_max_seq, error) && !error, "cannot register merge history");
        inputs.push_back(id);
    }
    const axiom::VersionRetention retained({3});
    auto md = Compact(directory, inputs, allocator, &retained, partitions, true);
    const auto check = [&](bool old_snapshot) {
        axiom::BucketMetadata loaded;
        Require(!loaded.load_from_disk(directory, md.bucket_id) && loaded.has_merge_operands &&
                loaded.has_multi_versions, "merge metadata did not survive reopen");
        axiom::SortedRunReader reader;
        Require(reader.Open(Paths(directory, loaded), directory + "/" + loaded.bucket_id + ".vpmeta",
            false, 0, false), "cannot reopen deferred chain");
        Bytes key, value;
        for (uint8_t k = 0; k < 32; ++k) {
            const Bytes expected_key = k == 0 ? Bytes{} : Bytes{k};
            for (uint64_t seq = 4; seq >= (old_snapshot ? 1u : 3u); --seq) {
                const auto type = seq % 2 == 0 ? axiom::RecordType::kMerge :
                    seq == 3 && k % 2 ? axiom::RecordType::kDelete : axiom::RecordType::kPut;
                const Bytes expected = axiom::IsDeletion(type) || (seq % 2 == 0 && k == 0) ? Bytes{} :
                    Bytes{static_cast<uint8_t>(seq % 2 == 0 ? 'x' + (seq - 2) / 2 : 'b')};
                Require(reader.Next(key, value) && key == expected_key && value == expected &&
                    reader.LastSequence() == seq && reader.LastType() == type,
                    "compaction dropped/reordered an operand, base or snapshot chain");
            }
        }
        Require(!reader.Next(key, value) && !reader.Status(), "extra merge history survived");
    };
    check(true);
    md = Compact(directory, {md.bucket_id}, allocator, nullptr, partitions, true);
    check(false);
    axiom::MergeOperatorRegistry operators({}, false);
    operators.Install(0, std::make_shared<Append>());
    // An outside record could interleave with this chain: leave it deferred.
    md = Compact(directory, {md.bucket_id}, allocator, nullptr, partitions, true, &operators, 3);
    check(false);
    md = Compact(directory, {md.bucket_id}, allocator, nullptr, partitions, true, &operators);
    axiom::SortedRunReader reader;
    Require(reader.Open(Paths(directory, md), directory + "/" + md.bucket_id + ".vpmeta",
        false, 0, false), "cannot reopen resolved compaction");
    Bytes key, value;
    for (uint8_t k = 0; k < 32; ++k) {
        const Bytes expected_key = k == 0 ? Bytes{} : Bytes{k};
        Require(reader.Next(key, value) && key == expected_key && reader.LastSequence() == 4,
                "resolved compaction changed identity/sequence");
        if (k == 1) {
            Require(reader.LastType() == axiom::RecordType::kMerge && value == Bytes{'y'},
                    "callback refusal corrupted deferred operand");
            Require(reader.Next(key, value) && key == expected_key && reader.LastSequence() == 3 &&
                reader.LastType() == (k == 1 ? axiom::RecordType::kDelete : axiom::RecordType::kPut) &&
                value == (k == 1 ? Bytes{} : Bytes{'b'}), "refused resolution lost original base");
        } else {
            const Bytes expected = k == 2 ? Bytes(1000, 'e') :
                k == 0 ? Bytes{'b'} : k % 2 ? Bytes{'y'} : Bytes{'b', 'y'};
            Require(reader.LastType() == axiom::RecordType::kPut && value == expected,
                    "compaction did not resolve the merge base/deletion");
        }
    }
    Require(!reader.Next(key, value) && !reader.Status(), "resolved compaction leaked old history");
}

void RebasedPayloads(const std::string& directory, bool aligned) {
    std::filesystem::create_directories(directory);
    axiom::BucketIdAllocator allocator(directory, 31);
    std::error_code error;
    Require(allocator.Load(error) && !error, "cannot load rebase allocator");
    Model model;
    std::vector<std::string> inputs;
    const size_t sizes[] = {0, 1, 117, 127, 128, 255, 4090, 4094, 4096, (1u << 20) + 23};
    uint64_t first_base = 0;
    for (uint8_t source = 0; source < 2; ++source) {
        axiom::Memtable table(4u << 20);
        const uint64_t base = source == 0 ? 1 : (uint64_t{1} << 42);
        for (uint8_t i = 0; i < 40; ++i) {
            Bytes key = source == 0 && i == 0 ? Bytes{} : Bytes{source, i};
            if (i == 1) key.resize(128, source);
            Bytes value(sizes[i % std::size(sizes)]);
            for (size_t j = 0; j < value.size(); ++j)
                value[j] = static_cast<uint8_t>(j * 31 + i * 7 + source);
            const uint64_t sequence = base + i;
            Require(table.Put(key.data(), key.size(), value.data(), value.size(), sequence) ==
                axiom::Memtable::PutResult::kInserted, "cannot prepare rebased payload");
            model[key].emplace(sequence, Record{std::move(value), axiom::RecordType::kPut});
        }
        const auto id = allocator.AllocateBucket(error);
        auto md = axiom::FlushMemtables({&table}, id, directory, 16, 1, 3,
            nullptr, error, nullptr, aligned, 0, axiom::kTypedRecordFormat);
        Require(md && !error, "cannot flush rebased payloads");
        if (source == 0) first_base = md->record_base_seq;
        else {
            Require(md->record_base_seq > first_base &&
                axiom::RecordVarint64Size(((base - first_base) << 3) + 1) >
                axiom::RecordVarint64Size(((base - md->record_base_seq) << 3) + 1),
                "test must force a wider sequence header during compaction");
        }
        Require(allocator.RegisterCompactedRun(allocator.ParseBucketId(id), md->record_base_seq,
            md->record_max_seq, error) && !error, "cannot register rebased payloads");
        inputs.push_back(id);
    }
    auto output = Compact(directory, inputs, allocator, nullptr, 1, aligned);
    Require(output.record_base_seq == first_base, "compaction changed the expected output base");
    Check(directory, output, model, {}, true, {});
    // A second merge takes the unchanged-encoding path. Both paths must
    // preserve the same payloads and absolute sequences after metadata reload.
    output = Compact(directory, {output.bucket_id}, allocator, nullptr, 1, aligned);
    Check(directory, output, model, {}, true, {});
}
} // namespace
int main() {
    const auto root = std::filesystem::temp_directory_path() /
        ("axiom-compaction-versions-" + std::to_string(getpid()));
    try {
        RebasedPayloads((root / "rebase-packed").string(), false);
        RebasedPayloads((root / "rebase-aligned").string(), true);
        MergeChains((root / "merge-serial").string(), 1);
        MergeChains((root / "merge-partitioned").string(), 4);
        Exercise((root / "serial").string(), false, 1, false);
        Exercise((root / "partitioned").string(), true, 4, false);
        Exercise((root / "large-group").string(), false, 4, true);
        std::cout << "PASS selective compaction history and reclamation after reader release\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << " evidence=" << root << '\n';
        return 1;
    }
}
