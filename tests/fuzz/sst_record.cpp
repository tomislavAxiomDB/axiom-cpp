#include "record_page.h"
#include "sorted_run_reader.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <vector>
#include <unistd.h>

namespace {
using Bytes = std::vector<uint8_t>;
void Check(bool ok) { if (!ok) std::abort(); }
struct Record {
    Bytes key, value;
    uint64_t sequence;
    axiom::RecordType type;
    bool operator==(const Record& other) const {
        return key == other.key && value == other.value && sequence == other.sequence && type == other.type;
    }
};
struct Fixture {
    std::filesystem::path root, file;
    Fixture() {
        const char* base = std::getenv("AXIOM_RECORD_FUZZ_ROOT");
        Check(base && std::filesystem::path(base).is_absolute() && std::filesystem::is_directory(base));
        std::string name = (std::filesystem::path(base) / "sst-record-XXXXXX").string();
        Check(mkdtemp(name.data()) != nullptr);
        root = name;
        file = root / "input.sst";
    }
    ~Fixture() { std::filesystem::remove_all(root); }
};
Bytes Pages(const Bytes& stream, const std::vector<size_t>& starts, uint32_t page_format) {
    const size_t payload = axiom::RecordPageEnd(page_format) - 2;
    const size_t pages = std::max(size_t{1}, (stream.size() + payload - 1) / payload);
    Bytes image(pages * axiom::kRecordPageBytes);
    for (size_t p = 0; p != pages; ++p) {
        auto* page = image.data() + p * axiom::kRecordPageBytes;
        const size_t begin = p * payload;
        const auto start = std::lower_bound(starts.begin(), starts.end(), begin);
        if (start != starts.end() && *start < begin + payload)
            axiom::WriteRecordPageHeader(page, static_cast<uint16_t>(*start - begin + 2), false);
        if (begin < stream.size()) std::copy_n(stream.data() + begin, std::min(payload, stream.size() - begin), page + 2);
        if (page_format == axiom::kChecksummedPageFormat) axiom::FinalizeRecordPage(page);
    }
    return image;
}
void Append(Bytes& stream, const Record& record, uint32_t format, uint64_t base) {
    axiom::EncodedRecordHeader header;
    Check(header.Encode(format, base, static_cast<uint32_t>(record.key.size()),
                        static_cast<uint32_t>(record.value.size()), record.sequence, record.type));
    stream.insert(stream.end(), header.key_length.begin(), header.key_length.begin() + header.key_length_bytes);
    stream.insert(stream.end(), record.key.begin(), record.key.end());
    stream.insert(stream.end(), header.metadata.begin(), header.metadata.begin() + header.metadata_bytes);
    stream.insert(stream.end(), record.value.begin(), record.value.end());
}
struct Result {
    std::vector<Record> records;
    std::error_code error;
};
Result Read(const Fixture& fixture, uint32_t format, uint32_t page_format,
            uint64_t base, bool view, size_t chunk, size_t image_bytes) {
    axiom::SortedRunReader reader;
    Result result;
    if (!reader.Open({fixture.file.string()}, "", false, 0, false, nullptr, chunk, nullptr,
                     format, base, base, page_format,
                     page_format == axiom::kChecksummedPageFormat ? axiom::kXxh3PageChecksum : axiom::kNoPageChecksum)) {
        result.error = reader.Status();
        Check(bool(result.error));
        return result;
    }
    Bytes key, value;
    for (;;) {
        axiom::SortedRunReader::RecordView record;
        const bool next = view ? reader.NextView(record, key, value) : reader.Next(key, value);
        if (!next) {
            if (view) Check(record.key_data == nullptr && record.value_data == nullptr && record.encoded_data == nullptr);
            break;
        }
        if (view) {
            Record item{{}, {}, record.sequence, record.type};
            if (record.key_size) item.key.assign(record.key_data, record.key_data + record.key_size);
            if (record.value_size) item.value.assign(record.value_data, record.value_data + record.value_size);
            result.records.push_back(std::move(item));
        } else result.records.push_back({key, value, reader.LastSequence(), reader.LastType()});
        // Every successful record consumes at least one byte. A malformed
        // stream cannot cause an unbounded sequence of successful advances.
        Check(result.records.size() <= image_bytes);
    }
    result.error = reader.Status();
    reader.Close();
    return result;
}
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 2) return 0;
    static Fixture fixture;
    const uint32_t format = (data[0] & 1) ? axiom::kTypedRecordFormat : axiom::kLegacyRecordFormat;
    const uint32_t page_format = (data[0] & 2) ? axiom::kChecksummedPageFormat : axiom::kLegacyPageFormat;
    const unsigned mode = (data[0] >> 2) & 3;
    const uint64_t base = data[1];
    Bytes image;
    std::vector<Record> expected;
    if (mode == 0) image.assign(data + 2, data + size); // Actual file, including page headers/checksums.
    else if (mode == 1) image = Pages(Bytes(data + 2, data + size), {0}, page_format);
    else {
        Bytes stream;
        std::vector<size_t> starts;
        const unsigned records = format == axiom::kTypedRecordFormat ? 4 : 1;
        for (unsigned i = 0; i != records; ++i) {
            Record record{{static_cast<uint8_t>('a' + i)}, {}, base + (format == axiom::kTypedRecordFormat ? i : 0),
                          static_cast<axiom::RecordType>(i)};
            if (!axiom::IsDeletion(record.type)) record.value.assign(data + 2, data + size);
            starts.push_back(stream.size());
            Append(stream, record, format, base);
            expected.push_back(std::move(record));
        }
        image = Pages(stream, starts, page_format);
        if (mode == 3) {
            const size_t at = (size_t{data[0]} * 256 + data[1]) % image.size();
            image[at] ^= uint8_t{1} << (data[1] % 8);
            // Keep integrity valid to reach structural decoder checks.
            if (page_format == axiom::kChecksummedPageFormat)
                axiom::FinalizeRecordPage(image.data() + at / axiom::kRecordPageBytes * axiom::kRecordPageBytes);
        }
    }
    {
        std::ofstream output(fixture.file, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(image.data()), image.size());
        output.close();
        Check(bool(output));
    }
    const size_t chunk = (data[0] & 16) ? axiom::kRecordPageBytes :
        std::max(size_t{1}, (image.size() + axiom::kRecordPageBytes - 1) / axiom::kRecordPageBytes) * axiom::kRecordPageBytes;
    const auto copied = Read(fixture, format, page_format, base, false, chunk, image.size());
    const auto viewed = Read(fixture, format, page_format, base, true, chunk, image.size());
    Check(copied.error == viewed.error && copied.records == viewed.records);
    if (mode == 2) Check(!copied.error && copied.records == expected);
    std::ifstream input(fixture.file, std::ios::binary);
    const Bytes after{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    Check(after == image);
    return 0;
}
