#include "flush_range_writer.h"
#include "record_page.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace {
namespace fs = std::filesystem;
constexpr size_t kPage = 4096;
constexpr size_t kSstPages = 16384;

void Require(bool value, const char* why) {
    if (!value) throw std::runtime_error(why);
}

std::string Segment(uint64_t id) {
    std::ostringstream name;
    name << "bucket-0-" << std::hex << std::setfill('0') << std::setw(4) << id;
    return name.str();
}

std::vector<uint8_t> ReadFile(const fs::path& path, bool verify = true) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    Require(bool(in), "cannot reopen SST");
    const auto size = in.tellg();
    Require(size >= 0, "cannot size SST");
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    in.seekg(0);
    if (!bytes.empty()) in.read(reinterpret_cast<char*>(bytes.data()), bytes.size());
    Require(bool(in), "short SST read");
    for (size_t p = 0; verify && p < bytes.size(); p += kPage)
        Require(axiom::VerifyRecordPage(bytes.data() + p, 2), "invalid output page checksum");
    return bytes;
}

std::array<uint8_t, kPage> ReadPage(const fs::path& path, size_t page) {
    std::ifstream in(path, std::ios::binary);
    Require(bool(in), "cannot reopen page");
    in.seekg(page * kPage);
    std::array<uint8_t, kPage> bytes{};
    in.read(reinterpret_cast<char*>(bytes.data()), bytes.size());
    Require(bool(in), "short page read");
    for (size_t p = 0; p < bytes.size(); p += kPage)
        Require(axiom::VerifyRecordPage(bytes.data() + p, 2), "invalid output page checksum");
    return bytes;
}

size_t ThreadCount() {
    return static_cast<size_t>(std::distance(fs::directory_iterator("/proc/self/task"),
                                           fs::directory_iterator{}));
}

// A native borrowed-snapshot fixture, with exactly the MemtableSlot length
// encoding. Most records intentionally share one immutable value allocation;
// the rollover test writes 64 MiB without requiring a second 64 MiB test arena.
struct Input {
    std::vector<std::array<uint8_t, 8>> keys;
    std::vector<axiom::MemtableSlot> slots;
    std::vector<uint8_t> default_value;
    std::vector<axiom::MemtableSnapshot> snapshots{1};
    std::vector<axiom::FlushSnapshotRange> ranges{1};
    std::vector<uint64_t> hashes;

    Input(size_t count, size_t value_bytes)
        : keys(count), slots(count), default_value(value_bytes, 0x69), hashes(count, UINT64_MAX) {
        Require(value_bytes < UINT16_MAX, "fixture default value too large");
        snapshots[0].reserve(count);
        for (size_t i = 0; i < count; ++i) {
            uint64_t number = i + 1;
            for (size_t b = 0; b < 8; ++b) {
                keys[i][7 - b] = static_cast<uint8_t>(number);
                number >>= 8;
            }
            slots[i].key = keys[i].data();
            slots[i].key_len_code = 8;
            slots[i].value = default_value.data();
            slots[i].value_len_code = static_cast<uint16_t>(value_bytes);
            slots[i].sequence_number = i + 1;
            snapshots[0].push_back({&slots[i]});
        }
        ranges[0] = {0, count};
    }

    axiom::FlushRangeWriteOptions Options(const fs::path& directory, uint64_t first = 0) {
        fs::create_directories(directory);
        axiom::FlushRangeWriteOptions options;
        options.snapshots = &snapshots;
        options.ranges = &ranges;
        options.bucket_id = "bucket-0";
        options.data_directory = directory.string();
        options.first_sstable_id = first;
        options.sstable_id_limit = first + 8;
        options.pages_before_flush = 16;
        options.chunk_num_pages = 16;
        options.hashes = hashes.data();
        options.hash_capacity = hashes.size();
        return options;
    }
};

// Independent MSB-first varint and page-header skipper, not the production
// writer/reader helpers. Legacy zero key length is padding; typed records
// encode key length plus one and carry a sequence/type tag before value length.
struct PayloadReader {
    const uint8_t* data;
    size_t size;
    size_t position = 2;

    uint8_t Byte() {
        if (position % kPage == 0) position += 2;
        Require(position < size, "payload overread");
        const uint8_t result = data[position++];
        if (position % kPage == kPage - 4) position += 4;
        return result;
    }
    uint32_t Varint() {
        uint32_t number = 0;
        for (unsigned i = 0; i < 5; ++i) {
            const uint8_t byte = Byte();
            number = (number << 7) | (byte & 127u);
            if ((byte & 128u) == 0) return number;
        }
        throw std::runtime_error("unterminated varint");
    }
    void Record(axiom::MemSpan key, axiom::MemSpan value, uint32_t typed_tag = 0) {
        Require(Varint() == key.len + (typed_tag != 0), "decoded key length mismatch");
        for (size_t i = 0; i < key.len; ++i)
            Require(Byte() == key.data[i], "decoded key mismatch");
        if (typed_tag != 0) Require(Varint() == typed_tag, "decoded record tag mismatch");
        Require(Varint() == value.len, "decoded value length mismatch");
        for (size_t i = 0; i < value.len; ++i)
            Require(Byte() == value.data[i], "decoded value mismatch");
    }
};

void AppendOracleVarint(std::vector<uint8_t>& bytes, uint32_t value) {
    int shift = 0;
    for (uint32_t remaining = value; remaining >= 128; remaining >>= 7) shift += 7;
    for (; shift >= 0; shift -= 7)
        bytes.push_back(static_cast<uint8_t>(((value >> shift) & 127u) |
                                            (shift != 0 ? 128u : 0u)));
}

void CheckMultiRecordPageOracle(const fs::path& directory, bool aligned) {
    Input input(193, 300);
    constexpr std::array<uint16_t, 8> lengths{{0, 1, 127, 128, 134, 255, 256, 300}};
    for (size_t i = 0; i < input.slots.size(); ++i)
        input.slots[i].value_len_code = lengths[i % lengths.size()];
    auto options = input.Options(directory);
    options.align_small_records = aligned;
    options.chunk_num_pages = 2;

    // Byte-at-a-time physical-page oracle, independent of both the optimized
    // four-copy path and the generic production slice/buffer state machine.
    std::vector<uint8_t> expected(kPage, 0);
    size_t position = 2;
    size_t strictly_inside = 0;
    const auto emit = [&](uint8_t byte) {
        expected[position++] = byte;
        if (position % kPage == kPage - 4) {
            position += 6;
            expected.resize((position / kPage + 1) * kPage, 0);
        }
    };
    for (const auto& record : input.snapshots[0]) {
        const auto key = record.key();
        const auto value = record.value();
        std::vector<uint8_t> encoded;
        AppendOracleVarint(encoded, key.len);
        for (size_t i = 0; i < key.len; ++i) encoded.push_back(key.data[i]);
        AppendOracleVarint(encoded, value.len);
        for (size_t i = 0; i < value.len; ++i) encoded.push_back(value.data[i]);
        const size_t remaining = kPage - 4 - position % kPage;
        const bool pad = aligned && position % kPage > 2 && encoded.size() > remaining;
        if (pad) {
            for (size_t i = 0; i < remaining; ++i) emit(0);
        } else if (encoded.size() < remaining) {
            ++strictly_inside;
        }
        const size_t page_start = position / kPage * kPage;
        if (expected[page_start] == 0 && expected[page_start + 1] == 0) {
            expected[page_start] = static_cast<uint8_t>((position % kPage) >> 8);
            expected[page_start + 1] = static_cast<uint8_t>(position % kPage);
        }
        for (uint8_t byte : encoded) emit(byte);
    }
    Require(strictly_inside > 160 && expected.size() > 4 * kPage,
            "page oracle did not exercise enough same-page records and transitions");
    axiom::FlushRangeWriteResult result;
    std::error_code error;
    Require(axiom::WriteFlushRange(options, &result, error) && !error,
            "multi-record page write failed");
    for (size_t p = 0; p < expected.size(); p += kPage) {
        const auto hash = static_cast<uint32_t>(XXH3_64bits(expected.data() + p, kPage - 4));
        for (unsigned i = 0; i < 4; ++i) expected[p + kPage - 4 + i] = hash >> (8 * i);
    }
    Require(ReadFile(directory / (Segment(0) + ".sst")) == expected,
            "same-page path differs from independent complete-page oracle");
    Require(result.hash_count == input.slots.size(), "same-page hash count mismatch");
    for (size_t i = 0; i < input.slots.size(); ++i)
        Require(input.hashes[i] == XXH3_64bits(input.keys[i].data(), input.keys[i].size()),
                "same-page path changed hash order or skipped a record");
}

void CheckExactPageAndEmpty(const fs::path& directory) {
    Input exact(1, 4079);  // 1 + 8 + 2 + 4079 == 4090, exactly one payload page.
    auto options = exact.Options(directory / "exact");
    axiom::FlushRangeWriteResult result;
    std::error_code error;
    Require(axiom::WriteFlushRange(options, &result, error) && !error, "exact page write failed");
    const auto bytes = ReadFile(directory / "exact" / (Segment(0) + ".sst"));
    Require(bytes.size() == 2 * kPage, "exact page must retain header-only tail page");
    Require(bytes[0] == 0 && bytes[1] == 2, "first page header mismatch");
    PayloadReader reader{bytes.data(), bytes.size()};
    reader.Record(exact.snapshots[0][0].key(), exact.snapshots[0][0].value());
    Require(reader.position == kPage, "exact payload did not end at page boundary");
    Require(std::all_of(bytes.begin() + kPage, bytes.end() - 4, [](uint8_t b) { return b == 0; }),
            "header-only page payload must remain zero");
    Require(result.metadata.chunks.size() == 1 &&
            result.metadata.chunks[0].end_page_index == 2 &&
            result.metadata.valid_pages_bitmap.size() == 1 &&
            result.metadata.valid_pages_bitmap[0] == 1, "exact tail metadata mismatch");

    Input empty_key(2, 0);
    empty_key.slots[0].key = nullptr;
    empty_key.slots[0].key_len_code = 0;
    options = empty_key.Options(directory / "legacy-empty-key");
    Require(!axiom::WriteFlushRange(options, &result, error) && error,
            "legacy empty key was ambiguously serialized as padding");
    options = empty_key.Options(directory / "empty-key");
    options.record_format = axiom::kTypedRecordFormat;
    options.record_base_seq = 1;
    options.record_max_seq = 2;
    // In-memory history anchors must never reach the persisted type tag.
    empty_key.slots[0].MarkHistoryAnchor();
    Require(axiom::WriteFlushRange(options, &result, error) && !error, "empty key write failed");
    const auto empty_bytes = ReadFile(directory / "empty-key" / (Segment(0) + ".sst"));
    PayloadReader empty_reader{empty_bytes.data(), empty_bytes.size()};
    for (const auto& record : empty_key.snapshots[0])
        empty_reader.Record(record.key(), record.value(),
            static_cast<uint32_t>(((record.sequence_number() - 1) << 3) | 1));
    Require(result.hash_count == 2 && empty_key.hashes[0] == XXH3_64bits(nullptr, 0),
            "empty key witness must use TRL hash, not MemSpanHash zero");
    Require(result.first_key.len == 0 && result.last_key.len == 8, "empty key endpoint lost");

    empty_key.ranges[0] = {1, 1};
    options = empty_key.Options(directory / "empty-range");
    options.hashes = nullptr;
    options.hash_capacity = 0;
    Require(axiom::WriteFlushRange(options, &result, error) && !error &&
            result.metadata.sstable_ids.empty() && result.hash_count == 0 &&
            fs::is_empty(directory / "empty-range"), "empty range created output");
}

void CheckAlignmentRolloverAndSpill(const fs::path& directory) {
    constexpr size_t full_pages = kSstPages - 1;
    constexpr size_t count = full_pages + 4;
    Input input(count, 4079);
    std::vector<uint8_t> partial(4063, 0x42);  // 4074 encoded bytes, 16 bytes left.
    std::vector<uint8_t> small(30, 0x13);      // 40 encoded bytes, forces padding.
    constexpr uint32_t large_size = 65537;
    std::vector<uint8_t> large(large_size + sizeof(uint32_t));
    std::memcpy(large.data(), &large_size, sizeof(large_size));
    for (size_t i = 0; i < large_size; ++i) large[i + 4] = static_cast<uint8_t>(i * 17 + 9);
    input.slots[full_pages].value = partial.data();
    input.slots[full_pages].value_len_code = partial.size();
    input.slots[full_pages + 1].value = small.data();
    input.slots[full_pages + 1].value_len_code = small.size();
    input.slots[full_pages + 2].value = large.data() + sizeof(uint32_t);
    input.slots[full_pages + 2].value_len_code = axiom::MemtableSlot::kExtendedLength;
    input.slots[full_pages + 3].value = small.data();
    input.slots[full_pages + 3].value_len_code = small.size();

    auto options = input.Options(directory, 5);
    options.align_small_records = true;
    options.chunk_num_pages = 1024;
    std::vector<std::string> names;
    std::vector<std::vector<uint64_t>> witnesses;
    const auto record_witness = [&](const std::string& segment, const uint64_t* hashes,
                                    size_t n) {
        // Borrowed span must already describe a completely written, reopenable SST.
        Require(fs::file_size(directory / (segment + ".sst")) % kPage == 0,
                "witness callback preceded complete pages");
        names.push_back(segment);
        witnesses.emplace_back(hashes, hashes + n);
        return true;
    };
    unsigned synchronous = 0, final = 0;
    const uint64_t* retained_final_hashes = nullptr;
    size_t retained_final_count = 0;
    options.persist_witness = [&](const std::string& segment, const uint64_t* hashes,
                                  size_t n, std::error_code&) {
        ++synchronous;
        Require(segment == Segment(5), "intermediate SST used final handoff");
        return record_witness(segment, hashes, n);
    };
    options.submit_final_witness = [&](const std::string& segment, const uint64_t* hashes,
                                       size_t n, std::error_code&) {
        ++final;
        Require(segment == Segment(6), "final handoff selected wrong SST");
        for (const auto& entry : fs::directory_iterator("/proc/self/fd")) {
            std::error_code error;
            const auto target = fs::read_symlink(entry.path(), error);
            Require(error || target != directory / (segment + ".sst"),
                    "final descriptor accepted before SST close");
        }
        retained_final_hashes = hashes;
        retained_final_count = n;
        return record_witness(segment, hashes, n);
    };
    axiom::FlushRangeWriteResult result;
    std::error_code error;
    Require(axiom::WriteFlushRange(options, &result, error) && !error, "rollover write failed");
    Require(result.metadata.sstable_ids == std::vector<uint64_t>({5, 6}), "physical SST IDs changed");
    Require(names == std::vector<std::string>({Segment(5), Segment(6)}), "witness seal order changed");
    Require(witnesses.size() == 2 && witnesses[0].size() == kSstPages && witnesses[1].size() == 3,
            "alignment padding assigned witness to preceding SST");
    Require(synchronous == 1 && final == 1 && retained_final_count == 3 &&
            retained_final_hashes == input.hashes.data() + kSstPages &&
            std::equal(retained_final_hashes, retained_final_hashes + retained_final_count,
                       witnesses[1].begin()),
            "final handoff did not retain the outer-owned final hash span");
    for (size_t i = 0; i < count; ++i) {
        const uint64_t expected = XXH3_64bits(input.keys[i].data(), input.keys[i].size());
        Require(input.hashes[i] == expected, "hash order/content mismatch");
        Require((i < kSstPages ? witnesses[0][i] : witnesses[1][i - kSstPages]) == expected,
                "per-SST witness ownership mismatch");
    }
    const auto first_path = directory / (Segment(5) + ".sst");
    Require(fs::file_size(first_path) == kSstPages * kPage, "first SST not exactly 64 MiB");
    for (size_t page_index : {size_t{0}, full_pages - 1, full_pages}) {
        const auto page = ReadPage(first_path, page_index);
        Require(page[0] == 0 && page[1] == 2, "aligned first-record offset changed");
        PayloadReader reader{page.data(), page.size()};
        reader.Record(input.snapshots[0][page_index].key(), input.snapshots[0][page_index].value());
        Require(std::all_of(page.begin() + std::min(reader.position, kPage - 4), page.end() - 4,
                            [](uint8_t b) { return b == 0; }), "alignment tail not zero");
    }
    const auto tail = ReadFile(directory / (Segment(6) + ".sst"));
    Require(tail.size() > 65536, "large value did not cross a 64 KiB buffer");
    PayloadReader reader{tail.data(), tail.size()};
    for (size_t i = full_pages + 1; i < count; ++i)
        reader.Record(input.snapshots[0][i].key(), input.snapshots[0][i].value());
    Require(result.metadata.chunks.front().start_page_index == 0 &&
            result.metadata.chunks.back().end_page_index == kSstPages + tail.size() / kPage,
            "range coordinates accidentally use physical SST IDs");
    for (size_t i = 0; i < kSstPages / 8; ++i)
        Require(result.metadata.valid_pages_bitmap[i] == 255, "lost full-page validity");
    Require(result.metadata.valid_pages_bitmap[kSstPages / 8] == 1 &&
            result.metadata.valid_pages_bitmap[kSstPages / 8 + 1] == 0 &&
            result.metadata.valid_pages_bitmap[kSstPages / 8 + 2] == 1,
            "continuation page marked as a record-start page");
    Require(result.metadata.chunk_separators.size() + 1 == result.metadata.chunks.size(),
            "rollover chunk boundary separator count changed");
}

void CheckReturnedFailure(const fs::path& directory, bool throwing, bool capacity_failure,
                          bool final_handoff = false) {
    Input input(128, 9000);
    auto options = input.Options(directory);
    size_t callbacks = 0;
    options.persist_witness = [&](const std::string&, const uint64_t*, size_t, std::error_code&) {
        ++callbacks;
        if (throwing) throw std::runtime_error("injected witness refusal");
        return false;
    };
    if (final_handoff) {
        options.submit_final_witness = std::move(options.persist_witness);
        options.persist_witness = {};
    }
    if (capacity_failure) options.hash_capacity = 32;
    const size_t threads = ThreadCount();
    axiom::FlushRangeWriteResult result;
    std::error_code error;
    Require(!axiom::WriteFlushRange(options, &result, error), "injected failure returned success");
    Require(error == std::make_error_code(capacity_failure ? std::errc::no_buffer_space : std::errc::io_error),
            "wrong failure category");
    Require(ThreadCount() == threads, "writer thread survived failed return");
    Require(result.metadata.sstable_ids.size() == 1, "failure lost cleanup file identity");
    Require(callbacks == (capacity_failure ? 0u : 1u), "unexpected witness after capacity refusal");
    if (capacity_failure) {
        Require(result.hash_count == 32 && input.hashes[32] == UINT64_MAX,
                "hash capacity refusal wrote past admitted slice");
        Require(result.telemetry.bytes_submitted >= 65536, "capacity failure lacked in-flight writes");
    }
    const auto path = directory / (Segment(0) + ".sst");
    const auto before = ReadFile(path, false);
    Require(!before.empty() && before.size() % kPage == 0, "failed output not complete submitted pages");
    for (const auto& entry : fs::directory_iterator("/proc/self/fd")) {
        std::error_code link_error;
        const auto target = fs::read_symlink(entry.path(), link_error);
        Require(link_error || target != path, "SST fd remained open after failure");
    }
    // Reusing the inode after return must be safe: no delayed writer may append
    // into the replacement after its failed lane has relinquished ownership.
    { std::ofstream out(path, std::ios::binary | std::ios::trunc); out << "reused"; }
    for (size_t i = 0; i < 100; ++i) std::this_thread::yield();
    Require(ReadFile(path, false) == std::vector<uint8_t>({'r','e','u','s','e','d'}),
            "late page write after failed return");
}

void CheckStreamingWitnessRemainsSynchronous(const fs::path& directory) {
    Input input(3, 100);
    auto options = input.Options(directory);
    options.snapshots = nullptr;
    options.ranges = nullptr;
    options.hashes = nullptr;
    options.hash_capacity = 0;
    options.record_max_seq = input.slots.size();
    size_t next = 0;
    options.next_record = [&](axiom::SortedInputRecord& record, std::error_code&) {
        if (next == input.slots.size()) return false;
        const auto& source = input.snapshots[0][next++];
        record = {source.key(), source.value(), source.sequence_number(), source.type()};
        return true;
    };
    unsigned synchronous = 0, handed_off = 0;
    options.persist_witness = [&](const std::string& segment, const uint64_t* hashes,
                                  size_t count, std::error_code&) {
        ++synchronous;
        Require(segment == Segment(0) && count == input.keys.size(),
                "streaming witness geometry changed");
        for (size_t i = 0; i < count; ++i)
            Require(hashes[i] == XXH3_64bits(input.keys[i].data(), input.keys[i].size()),
                    "streaming witness lost its local hashes");
        return true;
    };
    options.submit_final_witness = [&](const std::string&, const uint64_t*, size_t,
                                       std::error_code&) {
        ++handed_off;
        return false;
    };
    axiom::FlushRangeWriteResult result;
    std::error_code error;
    Require(axiom::WriteFlushRange(options, &result, error) && !error &&
            synchronous == 1 && handed_off == 0 && result.hash_count == input.keys.size(),
            "streaming local hashes escaped through final handoff");
    const auto bytes = ReadFile(directory / (Segment(0) + ".sst"));
    PayloadReader reader{bytes.data(), bytes.size()};
    for (const auto& record : input.snapshots[0]) reader.Record(record.key(), record.value());
}

void CheckExclusiveCreate(const fs::path& directory) {
    Input input(1, 10);
    auto options = input.Options(directory);
    const auto path = directory / (Segment(0) + ".sst");
    { std::ofstream out(path, std::ios::binary); out << "existing-authority"; }
    const auto before = ReadFile(path, false);
    axiom::FlushRangeWriteResult result;
    std::error_code error;
    Require(!axiom::WriteFlushRange(options, &result, error) &&
            error == std::make_error_condition(std::errc::file_exists), "overlapping ID was not refused");
    Require(ReadFile(path, false) == before && result.metadata.sstable_ids.empty() &&
            input.hashes[0] == UINT64_MAX, "exclusive refusal modified existing output");
}
}  // namespace

int main() {
    const fs::path directory = fs::temp_directory_path() /
        ("axiom-flush-range-writer-" + std::to_string(::getpid()));
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ignored; fs::remove_all(path, ignored); }
    } cleanup{directory};
    try {
        Require(fs::create_directory(directory), "temporary fixture directory already exists");
        CheckMultiRecordPageOracle(directory / "multi-aligned", true);
        CheckMultiRecordPageOracle(directory / "multi-spanning", false);
        CheckExactPageAndEmpty(directory);
        CheckAlignmentRolloverAndSpill(directory / "rollover");
        CheckReturnedFailure(directory / "false", false, false);
        CheckReturnedFailure(directory / "throw", true, false);
        CheckReturnedFailure(directory / "final-false", false, false, true);
        CheckReturnedFailure(directory / "final-throw", true, false, true);
        CheckReturnedFailure(directory / "capacity", false, true);
        CheckStreamingWitnessRemainsSynchronous(directory / "streaming");
        CheckExclusiveCreate(directory / "exclusive");
        std::cout << "flush range writer boundary/failure tests passed\n";
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}
