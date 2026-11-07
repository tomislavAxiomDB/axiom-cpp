#include "record_page.h"
#include "sorted_run_reader.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <new>
#include <stdexcept>
#include <vector>
#include <unistd.h>

namespace {
using Bytes = std::vector<uint8_t>;
namespace fs = std::filesystem;
thread_local size_t allocation_limit = 0, refused_bytes = 0;
void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
void Varint(Bytes& out, uint64_t value) {
    std::array<uint8_t, 10> bytes{};
    const auto count = axiom::EncodeVarint64(bytes.data(), bytes.size(), value);
    Require(count != 0, "encode length");
    out.insert(out.end(), bytes.begin(), bytes.begin() + count);
}
Bytes Pages(const Bytes& stream, uint32_t format) {
    const size_t payload = axiom::RecordPageEnd(format) - 2;
    Bytes image(((stream.size() + payload - 1) / payload) * axiom::kRecordPageBytes);
    for (size_t page = 0, at = 0; at < stream.size(); ++page) {
        auto* output = image.data() + page * axiom::kRecordPageBytes;
        axiom::WriteRecordPageHeader(output, page == 0 ? 2 : 0, false);
        const auto count = std::min(payload, stream.size() - at);
        std::copy_n(stream.data() + at, count, output + 2);
        at += count;
        if (format == axiom::kChecksummedPageFormat) axiom::FinalizeRecordPage(output);
    }
    return image;
}
void Write(const fs::path& path, const Bytes& image) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(image.data()), image.size());
    out.close();
    Require(bool(out), "write fixture");
}
Bytes Read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    Require(bool(in), "read fixture");
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
bool Open(axiom::SortedRunReader& reader, const std::vector<std::string>& paths,
          uint32_t record, uint32_t page) {
    return reader.Open(paths, "", false, 0, false, nullptr, axiom::kRecordPageBytes,
                       nullptr, record, 0, 7, page,
                       page == axiom::kChecksummedPageFormat ? axiom::kXxh3PageChecksum : axiom::kNoPageChecksum);
}
}

// Refuse the request before allocating: the negative control can safely test
// a 4 KiB image declaring a multi-GiB record. This is test-only link wrapping.
extern "C" void* __real__Znwm(size_t);
extern "C" void* __wrap__Znwm(size_t bytes) {
    if (allocation_limit && bytes > allocation_limit) {
        refused_bytes = bytes;
        throw std::bad_alloc();
    }
    return __real__Znwm(bytes);
}

int main(int argc, char** argv) {
    if (argc > 2) return 2;
    fs::path root;
    try {
        if (argc == 2) root = argv[1];
        else {
            std::string name = (fs::temp_directory_path() / "axiom-record-input-XXXXXX").string();
            Require(mkdtemp(name.data()) != nullptr, "create fixture parent");
            root = fs::path(name) / "records";
        }
        Require(root.is_absolute() && fs::create_directory(root), "fresh absolute fixture root required");
        unsigned rejected = 0, failures = 0, valid = 0, padding_cases = 0;
        for (uint32_t record : {axiom::kLegacyRecordFormat, axiom::kTypedRecordFormat}) {
            for (uint32_t page : {axiom::kLegacyPageFormat, axiom::kChecksummedPageFormat}) {
                for (bool view : {false, true}) {
                    for (bool key_length : {false, true}) {
                        Bytes stream;
                        if (key_length) {
                            Varint(stream, uint64_t{UINT32_MAX} + (record == axiom::kTypedRecordFormat));
                        } else {
                            Varint(stream, record == axiom::kTypedRecordFormat ? 2 : 1);
                            stream.push_back('k');
                            if (record == axiom::kTypedRecordFormat) Varint(stream, 1);
                            Varint(stream, UINT32_MAX);
                        }
                        const auto image = Pages(stream, page);
                        const auto path = root / (std::to_string(record) + "-" + std::to_string(page) +
                            "-" + std::to_string(view) + "-" + std::to_string(key_length) + ".sst");
                        Write(path, image);
                        axiom::SortedRunReader reader;
                        Require(Open(reader, {path.string()}, record, page), "open malformed fixture");
                        Bytes key, value;
                        axiom::SortedRunReader::RecordView result;
                        refused_bytes = 0;
                        allocation_limit = image.size();
                        bool accepted = false;
                        try { accepted = view ? reader.NextView(result, key, value) : reader.Next(key, value); }
                        catch (const std::bad_alloc&) {}
                        allocation_limit = 0;
                        if (accepted || refused_bytes || reader.Status() != std::errc::illegal_byte_sequence) {
                            ++failures;
                            std::cerr << "FAIL record=" << record << " page=" << page << " view=" << view
                                      << " key_length=" << key_length << " allocation_request=" << refused_bytes
                                      << " error=" << reader.Status().message() << '\n';
                        } else ++rejected;
                        reader.Close();
                        Require(Read(path) == image, "reader modified malformed input");
                    }
                    // A legitimate value can span both reader refills and SST
                    // files. Its bound is the remaining run, not one buffer/file.
                    const Bytes expected(3 * axiom::kRecordPageBytes, 0x5a);
                    Bytes stream;
                    Varint(stream, record == axiom::kTypedRecordFormat ? 2 : 1);
                    stream.push_back('v');
                    if (record == axiom::kTypedRecordFormat) Varint(stream, 25); // sequence 3, Put
                    Varint(stream, expected.size());
                    stream.insert(stream.end(), expected.begin(), expected.end());
                    const auto image = Pages(stream, page);
                    const auto first = root / "first.sst", second = root / "second.sst";
                    Write(first, Bytes(image.begin(), image.begin() + axiom::kRecordPageBytes));
                    Write(second, Bytes(image.begin() + axiom::kRecordPageBytes, image.end()));
                    axiom::SortedRunReader reader;
                    Require(Open(reader, {first.string(), second.string()}, record, page), "open valid fixture");
                    Bytes key, value;
                    axiom::SortedRunReader::RecordView result;
                    if (view) {
                        Require(reader.NextView(result, key, value) && result.key_size == 1 && result.key_data[0] == 'v' &&
                            result.value_size == expected.size() && std::equal(expected.begin(), expected.end(), result.value_data),
                            "view changed cross-file value");
                    } else Require(reader.Next(key, value) && key == Bytes{'v'} && value == expected, "copy changed cross-file value");
                    Require(reader.LastSequence() == (record == axiom::kTypedRecordFormat ? 3 : 7), "sequence changed");
                    Require(!reader.Next(key, value) && !reader.Status(), "valid input did not end cleanly");
                    ++valid;
                    for (size_t groups : {size_t{5}, size_t{6}, size_t{10}, size_t{11}}) {
                        Bytes padding(groups, 0x80);
                        padding.back() = 0;
                        const auto padded = Pages(padding, page);
                        const auto path = root / "padding.sst";
                        Write(path, padded);
                        axiom::SortedRunReader padding_reader;
                        Require(Open(padding_reader, {path.string()}, record, page), "open padded fixture");
                        const bool accepted = view ? padding_reader.NextView(result, key, value) : padding_reader.Next(key, value);
                        const bool too_long = groups > (record == axiom::kLegacyRecordFormat ? 5 : 10);
                        Require(!accepted && (too_long ? padding_reader.Status() == std::errc::illegal_byte_sequence : !padding_reader.Status()),
                                "copy/view disagree on overlong zero padding");
                        ++padding_cases;
                    }
                }
            }
        }
        std::cout << "record bounds rejected=" << rejected << " valid_cross_file=" << valid
                  << " padding_cases=" << padding_cases << " failures=" << failures << " fixture=" << root << '\n';
        return failures ? 1 : 0;
    } catch (const std::exception& error) {
        allocation_limit = 0;
        std::cerr << "FAIL " << error.what() << " fixture=" << root << '\n';
        return 1;
    }
}
