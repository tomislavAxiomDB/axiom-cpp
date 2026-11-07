#include "axiom/db.h"
#include "bucket_metadata.h"
#include "io_retry.h"
#include "record_page.h"
#include "sorted_run_reader.h"

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
using namespace axiom;
constexpr uint64_t kSlot = BucketMetadata::PAGES_PER_SSTABLE;
void Require(bool good, const std::string& message) {
    if (!good) throw std::runtime_error(message);
}
void Ok(std::error_code error) { Require(!error, error.message()); }
void Ok(const Status& status) { Require(status.ok(), status.ToString()); }
using Bytes = std::vector<uint8_t>;
Bytes Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    Require(bool(input), "read " + path.string());
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
void Write(const fs::path& path, const Bytes& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    output.close();
    Require(bool(output), "write " + path.string());
}
ChunkEntry Chunk(uint64_t begin, uint64_t end, uint64_t readable) {
    ChunkEntry result;
    result.start_page_index = begin;
    result.end_page_index = end;
    result.readable_end_page_index = readable;
    Require(BuildFenceBlob(nullptr, 0, 0, 1, true, &result.compressed_data), "build empty fence");
    return result;
}
BucketMetadata Metadata(std::initializer_list<uint64_t> ids) {
    BucketMetadata result;
    result.bucket_id = "bucket-7";
    result.bucket_number = 7;
    result.sstable_ids = ids;
    result.page_format = kChecksummedPageFormat;
    result.checksum_kind = kXxh3PageChecksum;
    return result;
}
fs::path Sst(const fs::path& directory, const BucketMetadata& metadata, size_t ordinal) {
    return SstablePath(directory.string(), metadata.bucket_id, metadata.sstable_ids.at(ordinal), metadata.file_number);
}
void Records(const fs::path& path, unsigned first, size_t count, size_t extra = 0) {
    Bytes image((count + extra) * kRecordPageBytes);
    for (size_t i = 0; i != count + extra; ++i) {
        auto* page = image.data() + i * kRecordPageBytes;
        WriteRecordPageHeader(page, 2, false);
        if (i < count) {
            page[2] = 1; page[3] = static_cast<uint8_t>(first + i);
            page[4] = 1; page[5] = static_cast<uint8_t>(first + i + 0x40);
        }
        FinalizeRecordPage(page);
    }
    Write(path, image);
}
SstableReadExtents Extents(const BucketMetadata& metadata, std::initializer_list<uint64_t> expected) {
    SstableReadExtents extents;
    Ok(metadata.BuildSstableReadExtents(&extents));
    Require(extents.size() == expected.size(), "extent count differs");
    size_t ordinal = 0;
    for (const auto pages : expected) {
        Require(extents[ordinal].sstable_id == metadata.sstable_ids[ordinal] &&
                extents[ordinal].minimum_pages == pages, "physical minimum used an SST id or dense page address");
        ++ordinal;
    }
    return extents;
}
bool Open(SortedRunReader& reader, const fs::path& directory, const BucketMetadata& metadata,
          size_t begin, size_t count, const SstableReadExtents* extents, bool explicit_codec = true) {
    std::vector<std::string> paths;
    for (size_t i = begin; i != begin + count; ++i) paths.push_back(Sst(directory, metadata, i).string());
    return reader.Open(paths, (directory / (metadata.bucket_id + ".vpmeta")).string(), false, 0, false,
                       nullptr, kRecordPageBytes, nullptr,
                       explicit_codec ? metadata.record_format : 0, metadata.record_base_seq,
                       metadata.record_max_seq, explicit_codec ? metadata.page_format : 0,
                       explicit_codec ? metadata.checksum_kind : 0, current_diagnostic_context, extents, begin);
}
void ExpectKeys(SortedRunReader& reader, const std::vector<uint8_t>& expected) {
    Bytes key, value;
    for (const auto number : expected) {
        Require(reader.Next(key, value) && key == Bytes{number} && value == Bytes{static_cast<uint8_t>(number + 0x40)},
                "reader changed dense short-file record sequence");
    }
    Require(!reader.Next(key, value) && !reader.Status(), "reader did not reach clean EOF after complete records");
    reader.Close();
}
void SparseAndTruncation(const fs::path& directory) {
    fs::create_directories(directory);
    auto metadata = Metadata({9, 73, UINT64_C(0x100000005)});
    metadata.chunks = {Chunk(0, 2, 2), Chunk(kSlot, kSlot + 3, kSlot + 3),
                       Chunk(2 * kSlot, 2 * kSlot + 2, 2 * kSlot + 2)};
    metadata.chunk_separators = {{0x20}, {0x30}};
    metadata.valid_pages_bitmap.resize((2 * kSlot + 9) / 8, 0xff);
    Records(Sst(directory, metadata, 0), 0x10, 2);
    Records(Sst(directory, metadata, 1), 0x20, 3);
    Records(Sst(directory, metadata, 2), 0x30, 2, 1); // Unpublished, checksum-valid zero tail.
    Extents(metadata, {2, 3, 2});
    Ok(metadata.save_runmeta_atomic(directory.string()));
    BucketMetadata loaded;
    Ok(loaded.load_from_disk(directory.string(), metadata.bucket_id));
    SortedRunReader reader;
    {
        unsigned attempts = 0;
        IoRetryContext context;
        context.SetTestFault([](void* argument, const char* site) {
            if (std::strcmp(site, "cmp-metadata-stat") != 0) return 0;
            ++*static_cast<unsigned*>(argument);
            return EIO;
        }, &attempts);
        IoRetryScope scope(&context);
        Require(!Open(reader, directory, loaded, 0, 3, nullptr) && attempts == 1 &&
                reader.Status() == std::errc::io_error,
                "explicit codec converted metadata I/O failure into raw-SST fallback");
    }
    Require(Open(reader, directory, loaded, 0, 3, nullptr), "explicit codec bypassed valid metadata discovery");
    ExpectKeys(reader, {0x10, 0x11, 0x20, 0x21, 0x22, 0x30, 0x31});
    // Removing only the extra unpublished tail remains valid. Every negative
    // below then removes exactly one committed physical page.
    const auto extra_path = Sst(directory, metadata, 2);
    const auto with_extra = Read(extra_path);
    Write(extra_path, Bytes(with_extra.begin(), with_extra.end() - kRecordPageBytes));
    Ok(loaded.load_from_disk(directory.string(), metadata.bucket_id));
    // Remove one required whole page from each short slot in turn. Remaining
    // pages retain valid checksums; neither a short interior slot nor a larger
    // following file may hide the committed page loss.
    const std::array<size_t, 3> required{{2, 3, 2}};
    for (size_t ordinal = 0; ordinal != 3; ++ordinal) {
        const auto path = Sst(directory, metadata, ordinal);
        const auto saved = Read(path);
        Write(path, Bytes(saved.begin(), saved.begin() + (required[ordinal] - 1) * kRecordPageBytes));
        const auto damaged = Read(path);
        for (size_t offset = 0; offset < damaged.size(); offset += kRecordPageBytes)
            Require(VerifyRecordPage(damaged.data() + offset, kChecksummedPageFormat), "truncation damaged a retained checksum");
        Require(loaded.load_from_disk(directory.string(), metadata.bucket_id) == std::errc::illegal_byte_sequence,
                "whole-page truncation accepted by recovery");
        Require(loaded.sstable_ids == metadata.sstable_ids && loaded.chunks.size() == metadata.chunks.size(),
                "failed metadata load replaced prior reader state");
        for (bool explicit_codec : {false, true}) {
            Require(!Open(reader, directory, metadata, 0, 3, nullptr, explicit_codec) &&
                    reader.Status() == std::errc::illegal_byte_sequence,
                    "reader treated pre-Open whole-page truncation as clean EOF");
            reader.Close();
        }
        Require(Read(path) == damaged, "failed recovery changed corrupt SST");
        Write(path, saved);
    }
    std::cout << "PASS short interior/sparse ids/unpublished tail; first/interior/last whole-page truncation rejected\n";
}
void ContinuationAndLegacy(const fs::path& directory) {
    fs::create_directories(directory);
    auto metadata = Metadata({42});
    metadata.chunks = {Chunk(0, 1, 2)};
    metadata.valid_pages_bitmap = {1};
    Extents(metadata, {2});
    Bytes stream{1, 0x17};
    std::array<uint8_t, VARINT_MAX_BYTES> encoded{};
    const size_t length_bytes = EncodeVarint(encoded.data(), encoded.size(), 5000);
    Require(length_bytes != 0, "encode continuation length");
    stream.insert(stream.end(), encoded.begin(), encoded.begin() + length_bytes);
    stream.insert(stream.end(), 5000, 0x56);
    Bytes image(2 * kRecordPageBytes);
    size_t consumed = 0;
    for (size_t i = 0; i != 2; ++i) {
        auto* page = image.data() + i * kRecordPageBytes;
        WriteRecordPageHeader(page, i == 0 ? 2 : 0, false);
        const size_t take = std::min(stream.size() - consumed, size_t{kChecksummedPagePayload});
        std::copy_n(stream.data() + consumed, take, page + 2);
        consumed += take; FinalizeRecordPage(page);
    }
    Write(Sst(directory, metadata, 0), image);
    Ok(metadata.save_runmeta_atomic(directory.string()));
    SortedRunReader reader;
    Require(Open(reader, directory, metadata, 0, 1, nullptr), "continuation extent open failed");
    Bytes key, value;
    Require(reader.Next(key, value) && key == Bytes{0x17} && value == Bytes(5000, 0x56) &&
            !reader.Next(key, value) && !reader.Status(), "continuation value lost its final page");
    reader.Close();
    Write(Sst(directory, metadata, 0), Bytes(image.begin(), image.begin() + kRecordPageBytes));
    Require(!Open(reader, directory, metadata, 0, 1, nullptr) &&
            reader.Status() == std::errc::illegal_byte_sequence, "continuation-only tail was not required");
    Write(Sst(directory, metadata, 0), image);
    metadata.chunks = {Chunk(0, 2, 0)}; // Legacy readable_end==0 uses the declared fence span.
    Extents(metadata, {2});
    Ok(metadata.save_runmeta_atomic(directory.string()));
    BucketMetadata loaded;
    Ok(loaded.load_from_disk(directory.string(), metadata.bucket_id));
    metadata.chunks = {Chunk(0, 0, 2)};
    Extents(metadata, {2}); // No new fence keys; durable continuation still counts.
    auto overlapping = Metadata({7, 9, 15});
    overlapping.chunks = {Chunk(2 * kSlot + 2, 2 * kSlot + 3, 0),
                          Chunk(0, 1, kSlot + 2), Chunk(kSlot + 1, kSlot + 3, kSlot + 4)};
    Extents(overlapping, {kSlot, 4, 3}); // Unordered overlapping tails and a leading hole.
    auto flat = Metadata({7});
    flat.fence_pointers_raw.resize(2 * flat.entry_size());
    auto flat_output = Extents(metadata, {2});
    Require(flat.BuildSstableReadExtents(&flat_output) == std::errc::operation_not_supported &&
            flat_output.size() == 1 && flat_output.front().sstable_id == 42 &&
            flat_output.front().minimum_pages == 2,
            "unsupported flat fence extent was guessed or changed prior output");
    auto malformed = metadata;
    malformed.chunks = {Chunk(0, kSlot + 1, kSlot + 1)};
    auto unchanged = Extents(metadata, {2});
    Require(malformed.BuildSstableReadExtents(&unchanged) == std::errc::illegal_byte_sequence &&
            unchanged.size() == 1 && unchanged.front().minimum_pages == 2,
            "invalid slot span changed an existing extent owner");
    auto range_only = Metadata({42});
    range_only.record_format = kTypedRecordFormat;
    range_only.record_max_seq = 1;
    range_only.valid_pages_bitmap = {0};
    RangeTombstoneIndex ranges;
    Ok(RangeTombstoneIndex::Build(std::vector<RangeTombstoneView>{{"a", "z", 1}}, 4096, &ranges));
    Ok(RangeTombstoneImage::Create(std::move(ranges), 4096, &range_only.range_tombstones));
    Records(Sst(directory, range_only, 0), 0, 0, 1);
    Extents(range_only, {0});
    Ok(range_only.save_runmeta_atomic(directory.string()));
    Ok(loaded.load_from_disk(directory.string(), range_only.bucket_id));
    Require(loaded.data_pages() == 0 && loaded.range_tombstones && loaded.range_tombstones->count() == 1,
            "range-only zero-fence placeholder was rejected or invented point pages");
    std::cout << "PASS continuation tails, zero-fence continuation and legacy readable-zero extent\n";
}
void FragmentsAndSubsets(const fs::path& directory) {
    fs::create_directories(directory);
    auto first = Metadata({5}); first.chunks = {Chunk(0, 2, 2)}; first.valid_pages_bitmap = {3};
    auto second = Metadata({UINT64_C(0x100000007)}); second.chunks = {Chunk(0, 3, 3)}; second.valid_pages_bitmap = {7};
    first.published_key_ranges = {{{0x10}, {0x12}}};
    second.published_key_ranges = {{{0x20}, {0x23}}};
    Records(Sst(directory, first, 0), 0x10, 2);
    Records(Sst(directory, second, 0), 0x20, 3);
    Ok(first.save_runmeta_fragment_atomic(directory.string(), 0));
    Ok(second.save_runmeta_fragment_atomic(directory.string(), 1));
    Ok(BucketMetadata::save_runmeta_manifest_atomic(directory.string(), first.bucket_id, {0, 1}));
    BucketMetadata assembled;
    Ok(assembled.load_from_disk(directory.string(), first.bucket_id));
    auto extents = Extents(assembled, {2, 3});
    const auto second_path = Sst(directory, second, 0);
    const auto second_image = Read(second_path);
    Require(!fs::exists(directory / (first.bucket_id + ".rmeta")), "fragment negative has a terminal metadata image");
    Write(second_path, Bytes(second_image.begin(), second_image.end() - kRecordPageBytes));
    Require(assembled.load_from_disk(directory.string(), first.bucket_id) == std::errc::illegal_byte_sequence,
            "manifest-only recovery accepted a truncated fragment-local required page");
    Write(second_path, second_image);
    Ok(assembled.load_from_disk(directory.string(), first.bucket_id));
    const auto retired = Sst(directory, first, 0), hidden = fs::path(retired.string() + ".retired");
    fs::rename(retired, hidden);
    SortedRunReader reader;
    Require(Open(reader, directory, assembled, 1, 1, &extents), "subset revalidated an already retired preceding SST");
    ExpectKeys(reader, {0x20, 0x21, 0x22});
    fs::rename(hidden, retired);
    auto suffix = assembled.trim_sstable_prefix(1);
    Require(suffix.has_value(), "valid fragment prefix did not trim");
    Extents(*suffix, {3});
    Ok(suffix->save_runmeta_atomic(directory.string()));
    fs::remove(retired);
    BucketMetadata reloaded;
    Ok(reloaded.load_from_disk(directory.string(), first.bucket_id));
    Require(Open(reader, directory, reloaded, 0, 1, nullptr), "rebased trimmed metadata did not reopen");
    ExpectKeys(reader, {0x20, 0x21, 0x22});
    const auto tail = Sst(directory, reloaded, 0);
    const auto bytes = Read(tail);
    Write(tail, Bytes(bytes.begin(), bytes.end() - kRecordPageBytes));
    Require(reloaded.load_from_disk(directory.string(), first.bucket_id) == std::errc::illegal_byte_sequence,
            "trimmed fragment whole-page truncation accepted");
    std::cout << "PASS fragment assembly, selected subset after retirement and persisted trimmed suffix\n";
}
void PublicRecovery(const fs::path& directory) {
    Options options;
    // Existing small correctness geometry; no benchmark or production change.
    options.disable_wal = true; options.memory_budget_bytes = 8u << 20;
    options.memtable_shards = 1; options.adaptive_memtable_shards = false;
    options.memtable_bytes = 256u << 10; options.flush_threads = 1;
    options.compaction_threads = 2; options.merge_partitions = 1;
    options.k_l0 = 2; options.k_general = 2; options.routing_bits = 12;
    const auto key = [](size_t i) { return "key-" + std::to_string(1000 + i); };
    const auto value = [](size_t i) { return std::string(128, static_cast<char>('a' + i % 26)); };
    std::unique_ptr<DB> database;
    Ok(DB::Open(options, directory.string(), &database));
    for (size_t i = 0; i != 128; ++i) Ok(database->Put({}, key(i), value(i)));
    Ok(database->Flush()); Ok(database->Close()); database.reset();
    fs::path selected;
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (entry.path().extension() != ".sst") continue;
        Require(selected.empty(), "public fixture unexpectedly produced multiple SSTs"); selected = entry.path();
    }
    Require(!selected.empty(), "public fixture has no SST");
    const auto original = Read(selected);
    Require(original.size() > kRecordPageBytes && original.size() % kRecordPageBytes == 0, "public fixture lacks removable whole page");
    Write(selected, Bytes(original.begin(), original.end() - kRecordPageBytes));
    const auto damaged = Read(selected);
    for (size_t offset = 0; offset < damaged.size(); offset += kRecordPageBytes)
        Require(VerifyRecordPage(damaged.data() + offset, kChecksummedPageFormat), "public truncation invalidated a retained checksum");
    std::map<fs::path, Bytes> authority;
    for (const auto& entry : fs::directory_iterator(directory))
        if (entry.path().extension() == ".rmeta" || entry.path().extension() == ".trl") authority.emplace(entry.path(), Read(entry.path()));
    for (size_t attempt = 0; attempt != 3; ++attempt) {
        const auto status = DB::Open(options, directory.string(), &database);
        Require(status.IsCorruption() && !database, "public Open did not reject whole-page SST loss as Corruption");
        Require(Read(selected) == damaged, "failed public Open changed truncated input");
        for (const auto& [path, bytes] : authority) Require(Read(path) == bytes, "failed public Open retired source authority");
    }
    Write(selected, original);
    Ok(DB::Open(options, directory.string(), &database));
    auto iterator = database->NewIterator(); iterator->SeekToFirst();
    for (size_t i = 0; i != 128; ++i) {
        Bytes found; Ok(database->Get({}, key(i), &found));
        Require(std::string(found.begin(), found.end()) == value(i) && iterator->Valid() &&
                iterator->key().ToString() == key(i) && iterator->value().ToString() == value(i), "repair/reopen lost full public model");
        iterator->Next();
    }
    Require(!iterator->Valid() && iterator->status().ok(), "repair/reopen has extra records");
    iterator.reset(); Ok(database->Close());
    std::cout << "PASS repeated public Open Corruption, unchanged authority, repaired full model\n";
}
} // namespace

int main() {
    std::string pattern = (fs::temp_directory_path() / "axiom-sst-extents-XXXXXX").string();
    const char* path = ::mkdtemp(pattern.data());
    if (!path) return 1;
    const fs::path root(path);
    try {
        SparseAndTruncation(root / "sparse");
        ContinuationAndLegacy(root / "continuation");
        FragmentsAndSubsets(root / "fragments");
        PublicRecovery(root / "database");
        fs::remove_all(root);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << "; fixture retained at " << root << '\n';
        return 1;
    }
}
