#include "axiom/sst_file_writer.h"
#include "bucket_metadata.h"
#include "external_run.h"
#include "sorted_run_reader.h"
#include "storage_io.h"
#include <filesystem>
#include <iostream>
#include <fcntl.h>
#include <unistd.h>

namespace {
void Require(bool ok, const std::string& why) { if (!ok) throw std::runtime_error(why); }
void Ok(const axiom::Status& status) { Require(status.ok(), status.ToString()); }
std::string Key(size_t i) {
    std::string key(4, '\0');
    for (size_t b = 0; b < 4; ++b) key[3 - b] = static_cast<char>(i >> (b * 8));
    if (i == 5) key.append(8193, 'z');
    return key;
}
void RoundTrip(const std::filesystem::path& root) {
    const auto path = (root / "full").string();
    size_t index = 0; std::string key, value;
    axiom::SstFileWriter::Source source = [&](auto* record, bool* end) {
        // Reuse both byte buffers; the writer must own fence/boundary bytes
        // before asking for another record. Values cross pages and SSTs.
        if (index == 72) { *end = true; return axiom::Status{}; }
        key = index == 0 ? std::string{} : Key(index);
        record->key = key;
        record->type = index == 0 || index % 7 ? axiom::SstFileWriter::Record::Type::kPut :
                                               axiom::SstFileWriter::Record::Type::kDelete;
        value = index == 0 || index % 7 == 0 ? std::string{} : std::string((1u << 20) + 100000, static_cast<char>(index));
        record->value = value;
        if (index == 71) {
            record->type = axiom::SstFileWriter::Record::Type::kDeleteRange;
            value = Key(100); record->value = value;
        }
        ++index; return axiom::Status{};
    };
    axiom::ExternalFileInfo info; Ok(axiom::SstFileWriter::Write({}, path, source, &info));
    Require(info.point_records == 71 && info.range_tombstones == 1, "external writer changed record counts");
    axiom::ExternalRun manifest; Ok(axiom::ExternalRun::Load(path, &manifest));
    Require(manifest.info.point_records == info.point_records && manifest.info.data_bytes == info.data_bytes,
            "external manifest changed its counters");
    for (const auto& file : manifest.files) {
        axiom::ExternalRun::File actual; Ok(axiom::ExternalRun::Inspect(path + "/" + file.name, &actual));
        Require(actual.bytes == file.bytes && actual.checksum == file.checksum, "external manifest lost file checksum");
    }
    axiom::BucketMetadata metadata; Require(!metadata.load_from_disk(path, "bucket-0"), "external metadata failed native load");
    Require(metadata.record_base_seq == 0 && metadata.record_max_seq == 0 && metadata.has_point_deletions &&
            metadata.range_tombstones && metadata.range_tombstones->count() == 1, "external sequence/type/range changed");
    Require(metadata.sstable_ids.size() >= 2, "external rollover fixture did not cross an SST");
    std::vector<std::string> files;
    for (auto id : metadata.sstable_ids) files.push_back(axiom::SstablePath(path, "bucket-0", id));
    axiom::SortedRunReader reader;
    Require(reader.Open(files, path + "/bucket-0.vpmeta", false, 0, false), "external native reader failed");
    std::vector<uint8_t> actual_key, actual_value;
    for (size_t i = 0; i < 71; ++i) {
        Require(reader.Next(actual_key, actual_value), "external native record is missing");
        const auto expected_key = std::string(1, '\0') + (i == 0 ? std::string{} : Key(i));
        const bool deleted = i != 0 && i % 7 == 0;
        Require(std::string(actual_key.begin(), actual_key.end()) == expected_key && reader.LastSequence() == 0 &&
                reader.LastType() == (deleted ? axiom::RecordType::kDelete : axiom::RecordType::kPut),
                "external native key/tag changed");
        Require(actual_value.size() == (deleted || i == 0 ? 0 : (1u << 20) + 100000) &&
                (actual_value.empty() || std::all_of(actual_value.begin(), actual_value.end(),
                    [i](uint8_t byte) { return byte == static_cast<uint8_t>(i); })), "external value bytes changed");
    }
    Require(!reader.Next(actual_key, actual_value) && !reader.Status(), "external native reader has extra or corrupt data");
    const auto& file = manifest.files.front();
    Ok(axiom::ExternalRun::Copy(path + "/" + file.name, (root / "copy").string(), file));
    const int fd = axiom::storage::open((path + "/" + file.name).c_str(), O_RDWR);
    Require(fd >= 0 && axiom::storage::pwrite(fd, "changed", 7, 32) == 7 && axiom::storage::close(fd) == 0,
            "cannot corrupt external checksum fixture");
    Require(axiom::ExternalRun::Copy(path + "/" + file.name, (root / "bad-copy").string(), file).IsCorruption(),
            "external payload corruption passed checksum verification");
    Require(axiom::SstFileWriter::Write({}, path, source).IsInvalidArgument(), "external writer overwrote existing output");
}
void Rejections(const std::filesystem::path& root) {
    const auto duplicate = (root / "duplicate").string(); size_t count = 0;
    const auto status = axiom::SstFileWriter::Write({}, duplicate, [&](auto* record, bool* end) {
        if (count++ == 2) *end = true;
        record->key = "same"; record->value = "value"; return axiom::Status{};
    });
    Require(status.IsInvalidArgument(), "external duplicate keys accepted");
    axiom::ExternalRun manifest;
    Require(axiom::ExternalRun::Load(duplicate, &manifest).IsCorruption(), "failed external write became ingestible");
    Require(axiom::SstFileWriter::Write({}, (root / "error").string(), [](auto*, bool*) {
        return axiom::Status::TimedOut("source stopped"); }).IsTimedOut(), "external source status was lost");
    const auto empty = (root / "empty").string();
    Ok(axiom::SstFileWriter::Write({}, empty, [](auto*, bool* end) { *end = true; return axiom::Status{}; }));
    Ok(axiom::ExternalRun::Load(empty, &manifest)); Require(manifest.info.point_records == 0, "empty external writer has points");
    bool emitted = false;
    const auto range = (root / "range").string();
    Ok(axiom::SstFileWriter::Write({}, range, [&](auto* record, bool* end) {
        if (emitted) *end = true;
        emitted = true; record->type = axiom::SstFileWriter::Record::Type::kDeleteRange;
        record->key = "a"; record->value = "z"; return axiom::Status{};
    }));
    axiom::BucketMetadata metadata; Require(!metadata.load_from_disk(range, "bucket-0") &&
        metadata.data_pages() == 0 && metadata.range_tombstones && metadata.range_tombstones->count() == 1,
        "range-only external run lost its marker");
}
void VerifyParallel(const std::filesystem::path& root) {
    const auto path = (root / "parallel").string();
    axiom::ExternalRun manifest; Ok(axiom::ExternalRun::Load(path, &manifest));
    Require(manifest.info.point_records == 4, "pooled parallel bundle lost records");
    for (const auto& file : manifest.files) {
        axiom::ExternalRun::File actual; Ok(axiom::ExternalRun::Inspect(path + "/" + file.name, &actual));
        Require(actual.bytes == file.bytes && actual.checksum == file.checksum, "pooled bundle checksum changed");
    }
    axiom::BucketMetadata metadata; Require(!metadata.load_from_disk(path, "bucket-0"), "pooled metadata missing");
    Require(metadata.sstable_ids.size() == 2 && metadata.sstable_ids[0] == 0 && metadata.sstable_ids[1] == 1,
            "pooled lane renames did not produce dense SST ids");
    std::vector<std::string> files;
    for (auto id : metadata.sstable_ids) files.push_back(axiom::SstablePath(path, "bucket-0", id));
    axiom::SortedRunReader reader;
    Require(reader.Open(files, path + "/bucket-0.vpmeta", false, 0, false), "pooled parallel reader failed");
    std::vector<uint8_t> key, value;
    for (char letter = 'a'; letter < 'e'; ++letter) {
        Require(reader.Next(key, value) && std::string(key.begin(), key.end()) == std::string(1, '\0') + letter &&
                std::string(value.begin(), value.end()) == std::string("value-") + letter,
                "pooled parallel record changed");
    }
    Require(!reader.Next(key, value) && !reader.Status(), "pooled parallel bundle has extra or corrupt records");
}
void Pool(const std::filesystem::path& root) {
    const axiom::storage::Options options{axiom::storage::Backend::PrewrittenFile, (root / "pool").string()};
    // Existing 256 MiB storage correctness-fixture capacity, not a benchmark.
    axiom::storage::CreatePrewrittenFile(options.path, 256ull << 20);
    // No host file can be created here; this also makes a host-path transfer
    // limit lookup differ from the actual backing device's capability.
    const std::filesystem::path logical = "/proc/axiom-external-pool-" + std::to_string(getpid());
    {
        axiom::storage::Mount mount(logical.string(), options);
        axiom::storage::Mount child((logical / "child").string(), {});
        Require(child.max_transfer_bytes() == mount.max_transfer_bytes(),
                "child database inherited the host path's device limit");
        std::error_code ec;
        Require(!axiom::storage::fs::create_directory(logical / "missing" / "child", ec) &&
                ec == std::errc::no_such_file_or_directory && !axiom::storage::fs::exists(logical / "missing"),
                "single-directory creation silently created its parent");
        Require(axiom::storage::fs::create_directory(logical / "existing", ec) && !ec &&
                !axiom::storage::fs::create_directory(logical / "existing", ec) && !ec,
                "single-directory creation did not reject an existing output");
        const int fd = axiom::storage::open((logical / "file").c_str(), O_CREAT | O_EXCL | O_WRONLY);
        Require(fd >= 0 && axiom::storage::close(fd) == 0, "cannot create file-parent fixture");
        Require(!axiom::storage::fs::create_directory(logical / "file", ec) && ec == std::errc::file_exists,
                "directory creation replaced a file");
        Require(!axiom::storage::fs::create_directory(logical / "file" / "child", ec) &&
                ec == std::errc::not_a_directory, "directory creation accepted a file parent");
        RoundTrip(logical); Rejections(logical);
        struct Cursor { char next, end; std::string key, value; };
        std::vector<Cursor> cursors{{'a', 'c', {}, {}}, {'c', 'c', {}, {}}, {'c', 'e', {}, {}}};
        std::vector<axiom::SstFileWriter::Source> sources;
        for (auto& cursor : cursors) sources.push_back([&cursor](auto* record, bool* end) {
            if (cursor.next == cursor.end) { *end = true; return axiom::Status{}; }
            cursor.key.assign(1, cursor.next++); cursor.value = "value-" + cursor.key;
            record->key = cursor.key; record->value = cursor.value; return axiom::Status{};
        });
        Ok(axiom::SstFileWriter::WriteParallel({}, (logical / "parallel").string(), sources));
        VerifyParallel(logical); mount.sync();
        Require(!std::filesystem::exists(logical), "exported files escaped the storage pool");
    }
    {
        axiom::storage::Mount reopened(logical.string(), options);
        VerifyParallel(logical);
    }
}
}
int main() {
    const auto path = std::filesystem::temp_directory_path() / ("axiom-external-" + std::to_string(getpid()));
    std::filesystem::create_directory(path);
    try { RoundTrip(path); Rejections(path); Pool(path); std::cout << "PASS directory/pool external encoding, SST rollover, parallel lanes, markers, checksums, rejection and pool reopen\n"; }
    catch (const std::exception& error) { std::cerr << "FAIL " << error.what() << " evidence=" << path << '\n'; return 1; }
}
