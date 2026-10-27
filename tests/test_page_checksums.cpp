#include "record_page.h"
#include "sorted_run_reader.h"
#include "flush.h"
#include "compaction.h"
#include "bucket_id_allocator.h"
#include "physical_run_files.h"
#include "io_retry.h"
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unistd.h>

namespace {
using namespace axiom;
void Require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
void Save(const std::string& path, const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary); out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    Require(bool(out), "write fixture");
}
void Codec() {
    std::array<uint8_t, 4096> page{};
    for (size_t i = 2; i < 2000; ++i) page[i] = static_cast<uint8_t>(i * 17);
    WriteRecordPageHeader(page.data(), 2, false); FinalizeRecordPage(page.data());
    Require(VerifyRecordPage(page.data(), kChecksummedPageFormat), "valid checksum rejected");
    for (size_t i = 0; i < page.size(); ++i) for (unsigned bit = 0; bit < 8; ++bit) {
        page[i] ^= 1u << bit;
        Require(!VerifyRecordPage(page.data(), kChecksummedPageFormat), "single-bit damage undetected");
        page[i] ^= 1u << bit;
    }
    Require(!ValidRecordPageFormat(2, 0) && !ValidRecordPageFormat(1, 1) &&
        !ValidRecordPageFormat(3, 1) && !ValidRecordPageFormat(2, 2), "unknown format accepted");
    for (size_t n = 0; n < 100000; ++n) for (uint32_t f : {1u, 2u}) {
        Require(RecordPageIndex(n, f) == n / (RecordPageEnd(f) - 2u), "page quotient");
        Require(RecordPagePosition(n, f) == n % (RecordPageEnd(f) - 2u), "page remainder");
    }
}
void Reader(const std::string& path, uint32_t codec, uint32_t format) {
    const size_t end = RecordPageEnd(format);
    std::vector<std::string> keys, values;
    std::vector<uint8_t> bytes(4096, 0); size_t pos = 2;
    auto emit = [&](uint8_t byte) {
        bytes[pos++] = byte;
        if (pos % 4096 == end % 4096) { pos += 4096 - end + 2; bytes.resize((pos / 4096 + 1) * 4096, 0); }
    };
    for (size_t length : {size_t{0}, size_t{1}, size_t{4077}, size_t{4090}, size_t{4094}, size_t{8190}, size_t{12000}}) {
        const size_t i = keys.size(); keys.push_back(codec == 2 && i == 0 ? "" : "k" + std::to_string(i));
        values.emplace_back(length, static_cast<char>('a' + i));
        const size_t base = pos / 4096 * 4096;
        if (bytes[base] == 0 && bytes[base + 1] == 0) WriteRecordPageHeader(bytes.data() + base, pos % 4096, false);
        EncodedRecordHeader h; Require(h.Encode(codec, 0, keys.back().size(), length, i + 1, RecordType::kPut), "encode fixture");
        for (size_t k = 0; k < h.key_length_bytes; ++k) emit(h.key_length[k]);
        for (uint8_t b : keys.back()) emit(b);
        for (size_t k = 0; k < h.metadata_bytes; ++k) emit(h.metadata[k]);
        for (uint8_t b : values.back()) emit(b);
    }
    // Include a completely empty terminal page as well as partial tails.
    bytes.resize(bytes.size() + 4096, 0);
    if (format == 2) for (size_t p = 0; p < bytes.size(); p += 4096) FinalizeRecordPage(bytes.data() + p);
    Save(path, bytes);
    for (bool view : {false, true}) for (bool prefetch : {false, true}) for (size_t chunk : {4096u, 8192u}) {
        SortedRunReader r;
        Require(r.Open({path}, path + ".vpmeta", false, 0, prefetch, nullptr, chunk, nullptr,
            codec, 0, 99, format, format == 2 ? 1 : 0), "reader open");
        std::vector<uint8_t> k, v; SortedRunReader::RecordView borrowed;
        for (size_t i = 0; i < keys.size(); ++i) {
            Require(view ? r.NextView(borrowed, k, v) : r.Next(k, v), "lost boundary record");
            std::string key = view ? std::string(reinterpret_cast<const char*>(borrowed.key_data), borrowed.key_size) : std::string(k.begin(), k.end());
            std::string value = view ? std::string(reinterpret_cast<const char*>(borrowed.value_data), borrowed.value_size) : std::string(v.begin(), v.end());
            Require(key == keys[i] && value == values[i], "boundary record differs");
            Require(r.LastSequence() == (codec == 2 ? i + 1 : 99), "sequence differs");
        }
        Require(!(view ? r.NextView(borrowed, k, v) : r.Next(k, v)) && !r.Status(), "terminal padding decoded as data");
    }
    if (format != 2) return;
    for (size_t offset : {size_t{0}, size_t{10}, size_t{4092}, bytes.size() - 4096 + 30}) {
        bytes[offset] ^= 1; Save(path, bytes);
        SortedRunReader r; Require(r.Open({path}, "", false, 0, true, nullptr, 8192, nullptr, codec, 0, 99, format, 1), "damaged reader open");
        std::vector<uint8_t> k, v; while (r.Next(k, v)) {}
        Require(r.Status() == std::errc::illegal_byte_sequence, "reader swallowed corruption");
        r.Close(); bytes[offset] ^= 1;
    }
    Save(path, bytes);
    SortedRunReader r;
    Require(!r.Open({path}, "", false, 0, false, nullptr, 4096, nullptr, codec, 0, 0, 2, 99) &&
        r.Status() == std::errc::illegal_byte_sequence, "reader accepted unknown checksum kind");
}
void MetadataFormats(const std::string& path, BucketMetadata md) {
    const auto name = path + "/" + md.bucket_id + ".rmeta";
    std::ifstream in(name, std::ios::binary);
    const std::vector<uint8_t> original((std::istreambuf_iterator<char>(in)), {});
    Require(original.size() > 32, "metadata fixture too small");
    for (size_t field : {original.size() - 16, original.size() - 12}) {
        auto changed = original; const uint32_t unknown = 99;
        std::memcpy(changed.data() + field, &unknown, sizeof(unknown));
        uint64_t hash = 1469598103934665603ull;
        for (size_t i = 0; i < changed.size() - 8; ++i) { hash ^= changed[i]; hash *= 1099511628211ull; }
        std::memcpy(changed.data() + changed.size() - 8, &hash, sizeof(hash)); Save(name, changed);
        BucketMetadata rejected;
        Require(rejected.load_from_disk(path, md.bucket_id) == std::errc::illegal_byte_sequence, "unknown metadata page codec accepted");
        SortedRunReader reader;
        Require(!reader.Open({md.get_sstable_path(0, path)}, path + "/" + md.bucket_id + ".vpmeta") &&
            reader.Status() == std::errc::illegal_byte_sequence, "auto reader accepted unknown metadata codec");
    }
    Save(name, original);
    md.page_format = 1; md.checksum_kind = 0;
    Require(!md.save_runmeta_atomic(path), "save legacy metadata");
    BucketMetadata legacy; Require(!legacy.load_from_disk(path, md.bucket_id) &&
        legacy.page_format == 1 && legacy.checksum_kind == 0, "legacy metadata did not imply unchecked pages");
    Save(name, original);
}
void Compaction(const std::string& path, int partitions) {
    std::filesystem::create_directories(path); std::error_code error;
    std::vector<std::string> files;
    for (size_t i = 0; i < 2; ++i) {
        Memtable table(4u << 20, 128); const std::string value(100, static_cast<char>('a' + i));
        for (size_t k = 0; k < 1000; ++k) {
            const auto key = std::to_string(1000 + k);
            Require(table.Put(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                reinterpret_cast<const uint8_t*>(value.data()), value.size(), i * 1000 + k) == Memtable::PutResult::kInserted, "fixture insert");
        }
        auto md = FlushMemtables({&table}, "bucket-" + std::to_string(i), path, 16, 16, 3, nullptr, error);
        Require(md && !error && md->page_format == 2 && md->checksum_kind == 1, "flush format");
        files.push_back(md->get_sstable_path(0, path));
        MetadataFormats(path, *md);
        BucketMetadata recovered; Require(!recovered.load_from_disk(path, md->bucket_id) &&
            recovered.page_format == 2 && recovered.checksum_kind == 1, "metadata codec round trip");
    }
    BucketIdAllocator ids(path, 7);
    Require(ids.RegisterCompactedRun(0, 0, 999, error) && ids.RegisterCompactedRun(1, 1000, 1999, error), "fixture run registration");
    { std::fstream f(files[1], std::ios::binary | std::ios::in | std::ios::out); f.seekp(12); char b = 0; f.write(&b, 1); }
    bool rejected = false;
    try {
        auto output = CompactRuns(path, {"bucket-0", "bucket-1"}, &ids, 16, 16, 3, false,
            nullptr, error, -1, 0, nullptr, -1, -1, nullptr, partitions);
        rejected = !output && error == std::errc::illegal_byte_sequence;
    } catch (const std::system_error& e) { rejected = e.code() == std::errc::illegal_byte_sequence; }
    Require(rejected, "compaction swallowed bad input");
    for (const auto& file : files) Require(std::filesystem::exists(file), "compaction retired a damaged source");
}
}
int main() {
    const auto root = (std::filesystem::temp_directory_path() / ("axiom-page-codec-" + std::to_string(getpid()))).string();
    try {
        std::filesystem::create_directories(root); Codec();
        for (uint32_t codec : {1u, 2u}) for (uint32_t format : {1u, 2u})
            Reader(root + "/c" + std::to_string(codec) + "p" + std::to_string(format) + ".sst", codec, format);
        for (int partitions : {1, 2}) Compaction(root + "/compact-" + std::to_string(partitions), partitions);
        std::cout << "PASS all page-bit flips, both record/page codecs, boundaries, continuation/padding, prefetch and compaction rejection\n";
    } catch (const std::exception& e) { std::cerr << "FAIL " << e.what() << " evidence=" << root << '\n'; return 1; }
}
