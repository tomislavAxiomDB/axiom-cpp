// DB::ExportRange: moving one key range between databases as files.
// Export at a snapshot, ingest into a second database whose family has a
// different id, delete the range from the source, and reopen the destination.
#include "axiom/db.h"
#include "axiom/sst_file_writer.h"

#include <cstdio>
#include <filesystem>
#include <iostream>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace {
using Model = std::map<std::string, std::string>;
void Require(bool ok, const std::string& why) { if (!ok) throw std::runtime_error(why); }
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
axiom::Options Fixture() {
    // The bounded correctness profile of test_ingest; never used for benchmarks.
    axiom::Options o; o.disable_wal = true; o.memory_budget_bytes = 8u << 20;
    o.memtable_shards = 2; o.adaptive_memtable_shards = false; o.memtable_bytes = 256u << 10;
    o.flush_threads = 2; o.compaction_threads = 2; o.k_l0 = 2; o.k_general = 2; o.routing_bits = 12;
    return o;
}
std::string Key(int i) { char text[16]; std::snprintf(text, sizeof(text), "k%06d", i); return text; }
Model Read(axiom::DB& db, const axiom::ColumnFamilyHandle& family, const std::string* lower = nullptr,
           const std::string* upper = nullptr, const axiom::Snapshot& snapshot = {}) {
    axiom::ReadOptions read; read.snapshot = snapshot;
    if (lower) read.iterate_lower_bound = axiom::Slice(*lower);
    if (upper) read.iterate_upper_bound = axiom::Slice(*upper);
    Model out;
    auto iterator = db.NewIterator(read, family);
    for (iterator->SeekToFirst(); iterator->Valid(); iterator->Next())
        out[iterator->key().ToString()] = iterator->value().ToString();
    Ok(iterator->status());
    return out;
}

void MoveRange(const std::filesystem::path& root) {
    const std::string lower = Key(100), upper = Key(500);
    std::unique_ptr<axiom::DB> a;
    Ok(axiom::DB::Open(Fixture(), (root / "a").string(), &a));
    std::unique_ptr<axiom::ColumnFamilyHandle> users;
    Ok(a->CreateColumnFamily("users", {}, &users));
    const auto& base = a->DefaultColumnFamily();
    for (int i = 0; i < 1000; ++i) {
        Ok(a->Put({}, *users, Key(i), "user-" + std::to_string(i)));
        Ok(a->Put({}, base, Key(i), "base-" + std::to_string(i)));
    }
    Ok(a->Delete({}, *users, Key(150)));
    Ok(a->DeleteRange({}, *users, Key(200), Key(210)));
    Ok(a->Flush());
    // Part of the range on disk, part still in memory at the snapshot.
    for (int i = 300; i < 310; ++i) Ok(a->Put({}, *users, Key(i), "memory-" + std::to_string(i)));
    const auto snapshot = a->GetSnapshot();
    const Model expected = Read(*a, *users, &lower, &upper, snapshot);
    Require(expected.size() == 400 - 1 - 10 && expected.at(Key(305)) == "memory-305" &&
            !expected.count(Key(150)) && !expected.count(Key(205)), "fixture model is wrong");
    // Changes after the snapshot are not exported.
    Ok(a->Put({}, *users, Key(120), "after"));
    Ok(a->Delete({}, *users, Key(130)));
    Ok(a->Put({}, *users, Key(150), "revived"));

    // The destination creates another family first, so "users" gets a different id.
    std::unique_ptr<axiom::DB> b;
    Ok(axiom::DB::Open(Fixture(), (root / "b").string(), &b));
    std::unique_ptr<axiom::ColumnFamilyHandle> pad, destination;
    Ok(b->CreateColumnFamily("pad", {}, &pad));
    Ok(b->CreateColumnFamily("users", {}, &destination));
    Require(destination->id() != users->id(), "fixture families share an id");

    axiom::ExportRangeOptions keep_id; keep_id.snapshot = snapshot;
    Ok(a->ExportRange(*users, lower, upper, (root / "source-id").string(), keep_id));
    Require(b->IngestExternalFile(*destination, (root / "source-id").string()).IsInvalidArgument(),
            "a bundle naming the source family id was ingested into another id");

    axiom::ExportRangeOptions options; options.snapshot = snapshot;
    options.destination_family_id = destination->id();
    axiom::ExternalFileInfo info;
    Ok(a->ExportRange(*users, lower, upper, (root / "bundle").string(), options, &info));
    Require(info.point_records == expected.size() && info.range_tombstones == 0,
            "export wrote " + std::to_string(info.point_records) + " records for " +
            std::to_string(expected.size()) + " live keys");
    Ok(b->IngestExternalFile(*destination, (root / "bundle").string()));
    Require(Read(*b, *destination) == expected, "destination does not hold exactly the exported range");
    Require(Read(*b, *pad).empty() && Read(*b, b->DefaultColumnFamily()).empty(),
            "ingest wrote outside the destination family");

    // The source drops the moved range; its neighbours and other family stay.
    Ok(a->DeleteRange({}, *users, lower, upper));
    Require(Read(*a, *users, &lower, &upper).empty(), "source still holds moved keys");
    std::vector<uint8_t> value;
    Ok(a->Get({}, *users, Key(99), &value)); Ok(a->Get({}, *users, Key(500), &value));
    Require(Read(*a, base, &lower, &upper).size() == 400, "another family's range was touched");

    // An empty range exports an empty bundle, and ingesting it changes nothing.
    const std::string far_lower = Key(5000), far_upper = Key(6000);
    options.snapshot = {};
    Ok(a->ExportRange(*users, far_lower, far_upper, (root / "empty").string(), options, &info));
    Require(info.point_records == 0, "empty range exported records");
    Ok(b->IngestExternalFile(*destination, (root / "empty").string()));

    // Rejections: inverted or empty bounds, an existing directory, TTL families.
    Require(a->ExportRange(*users, upper, lower, (root / "bad").string()).IsInvalidArgument(),
            "inverted export range accepted");
    Require(a->ExportRange(*users, lower, lower, (root / "bad").string()).IsInvalidArgument(),
            "empty export range accepted");
    Require(!a->ExportRange(*users, lower, upper, (root / "bundle").string(), options).ok(),
            "export overwrote an existing directory");
    axiom::ColumnFamilyOptions ttl_options; ttl_options.ttl_seconds = 3600;
    std::unique_ptr<axiom::ColumnFamilyHandle> expiring;
    Ok(a->CreateColumnFamily("expiring", ttl_options, &expiring));
    Ok(a->Put({}, *expiring, Key(1), "x"));
    Require(a->ExportRange(*expiring, lower, upper, (root / "ttl").string()).IsNotSupported(),
            "TTL family export was not refused");
    Ok(a->Close());

    // The ingested range survives reopening the destination.
    Ok(b->Close()); b.reset(); destination.reset(); pad.reset();
    Ok(axiom::DB::Open(Fixture(), (root / "b").string(), &b));
    std::unique_ptr<axiom::ColumnFamilyHandle> reopened;
    Ok(b->GetColumnFamily("users", &reopened));
    Require(Read(*b, *reopened) == expected, "moved range changed after reopening the destination");
    Ok(b->Close());
}
void ApproximateSizes(const std::filesystem::path& root) {
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(Fixture(), (root / "sizes").string(), &db));
    std::unique_ptr<axiom::ColumnFamilyHandle> users, other;
    Ok(db->CreateColumnFamily("users", {}, &users));
    Ok(db->CreateColumnFamily("other", {}, &other));
    // Incompressible values: the estimate measures pages on disk, and
    // repetitive values would compress far below the bytes written.
    std::mt19937_64 random(20261103);
    const auto value = [&] {
        std::string bytes(200, '\0');
        for (auto& byte : bytes) byte = static_cast<char>(random());
        return bytes;
    };
    constexpr int kKeys = 20000;
    for (int i = 0; i < kKeys; ++i) Ok(db->Put({}, *users, Key(i), value()));
    for (int i = 0; i < kKeys; ++i) Ok(db->Put({}, *other, Key(i), value()));
    Ok(db->Flush());
    // Each record is a 7-byte key and a 200-byte value plus small headers.
    const double written = kKeys * (7.0 + 200.0);
    uint64_t all = 0, half = 0, below = 0, unflushed = 0;
    Ok(db->GetApproximateSize(*users, Key(0), Key(kKeys), &all));
    // Exporting the same range writes the same records into fresh pages:
    // an independent measure of the bytes the estimate should report.
    axiom::ExternalFileInfo exported;
    Ok(db->ExportRange(*users, Key(0), Key(kKeys), (root / "sizes-export").string(), {}, &exported));
    Require(exported.point_records == kKeys, "size fixture export missed records");
    Require(all >= 0.9 * written && all >= 0.8 * exported.data_bytes && all <= 1.5 * exported.data_bytes,
            "whole-family estimate " + std::to_string(all) + " for " + std::to_string(written) +
            " bytes written and " + std::to_string(exported.data_bytes) + " exported");
    Ok(db->GetApproximateSize(*users, Key(0), Key(kKeys / 2), &half));
    Require(half >= 0.4 * all && half <= 0.6 * all,
            "half-range estimate " + std::to_string(half) + " of " + std::to_string(all));
    Ok(db->GetApproximateSize(*users, "a", "b", &below));
    Require(below == 0, "range below every key estimated " + std::to_string(below) + " bytes");
    // Another family's identical keys are never counted, and memtable writes are not yet on disk.
    std::unique_ptr<axiom::ColumnFamilyHandle> fresh;
    Ok(db->CreateColumnFamily("fresh", {}, &fresh));
    for (int i = 0; i < 100; ++i) Ok(db->Put({}, *fresh, Key(i), value()));
    Ok(db->GetApproximateSize(*fresh, Key(0), Key(kKeys), &unflushed));
    Require(unflushed == 0, "memtable-only family estimated " + std::to_string(unflushed) + " bytes");
    Require(db->GetApproximateSize(*users, Key(5), Key(5), &below).IsInvalidArgument(),
            "empty size range accepted");
    Require(db->GetApproximateSize(*users, Key(0), Key(1), nullptr).IsInvalidArgument(),
            "null size output accepted");
    std::cout << "approximate sizes: whole " << all << " B, half " << half << " B for "
              << static_cast<uint64_t>(written) << " B written, " << exported.data_bytes << " B exported\n";
    Ok(db->Close());
}
// SstFileWriter::WriteParallel: lanes written concurrently, stitched into one
// run with dense SST ids. Ingest refuses non-dense ids or misplaced pages, so a
// successful ingest plus exact reads verifies the stitched bundle.
void ParallelBundle(const std::filesystem::path& root) {
    constexpr int kRecords = 48;
    const auto value_of = [](int i) { return std::string(i % 3 ? (3u << 20) : 100, static_cast<char>('a' + i % 26)); };
    const auto deleted = [](int i) { return i % 11 == 10; };
    struct Cursor { int next, end; std::string key, value; };
    const auto lane = [&](Cursor& c) {
        return axiom::SstFileWriter::Source([&c, &value_of, &deleted](axiom::SstFileWriter::Record* record, bool* done) {
            if (c.next == c.end) { *done = true; return axiom::Status{}; }
            const int i = c.next++;
            c.key = Key(i); record->key = c.key;
            if (deleted(i)) { c.value.clear(); record->type = axiom::SstFileWriter::Record::Type::kDelete; record->value = c.value; }
            else { c.value = value_of(i); record->type = axiom::SstFileWriter::Record::Type::kPut; record->value = c.value; }
            return axiom::Status{};
        });
    };
    std::vector<Cursor> cursors{{0, 16}, {16, 16}, {16, kRecords}};
    std::vector<axiom::SstFileWriter::Source> sources;
    for (auto& cursor : cursors) sources.push_back(lane(cursor));
    axiom::ExternalFileInfo info;
    Ok(axiom::SstFileWriter::WriteParallel({}, (root / "parallel").string(), sources, &info));
    Require(info.point_records == kRecords && info.data_bytes > (64u << 20), "parallel bundle lost records or SSTs");
    std::unique_ptr<axiom::DB> db;
    Ok(axiom::DB::Open(Fixture(), (root / "parallel-db").string(), &db));
    Ok(db->Put({}, Key(10), "older"));  // an ingested delete hides it
    Ok(db->IngestExternalFile((root / "parallel").string()));
    for (int i = 0; i < kRecords; ++i) {
        std::vector<uint8_t> value;
        const auto status = db->Get({}, Key(i), &value);
        if (deleted(i)) Require(status.IsNotFound(), "parallel bundle delete not applied at " + Key(i));
        else Require(status.ok() && std::string(value.begin(), value.end()) == value_of(i),
                     "parallel bundle value differs at " + Key(i));
    }
    Require(Read(*db, db->DefaultColumnFamily()).size() == static_cast<size_t>(kRecords - kRecords / 11),
            "parallel bundle record count differs");
    Ok(db->Close());
    // Lanes must be ordered and disjoint.
    std::vector<Cursor> overlapping{{0, 20}, {10, 30}};
    std::vector<axiom::SstFileWriter::Source> bad;
    for (auto& cursor : overlapping) bad.push_back(lane(cursor));
    Require(axiom::SstFileWriter::WriteParallel({}, (root / "overlap").string(), bad).IsInvalidArgument(),
            "overlapping writer lanes accepted");
    std::cout << "parallel bundle: 3 lanes (one empty), " << info.data_bytes << " B, ingested exactly\n";
}
}  // namespace

int main() {
    char pattern[] = "/tmp/axiom-range-export-XXXXXX";
    const char* created = ::mkdtemp(pattern);
    if (!created) return 2;
    const std::filesystem::path root(created);
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(path, error); }
    } cleanup{root};
    try {
        MoveRange(root);
        ApproximateSizes(root);
        ParallelBundle(root);
    } catch (const std::exception& error) {
        std::cerr << "range export: " << error.what() << '\n';
        return 1;
    }
    std::cout << "range export: snapshot export, id remap, ingest, source delete, reopen, size estimates and parallel bundles passed\n";
    return 0;
}
