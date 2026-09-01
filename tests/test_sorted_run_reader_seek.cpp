#include "sorted_run_reader.h"
#include "varint.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <system_error>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

namespace {

constexpr size_t kPageSize = 4096;
constexpr size_t kPagesPerSstable = 16384;

bool WriteSingleRecordSstable(const std::filesystem::path& path,
                              uint8_t key, uint8_t value) {
    std::array<uint8_t, kPageSize> page{};
    page[1] = 2;  // first fresh record starts immediately after the page header
    page[2] = 1;  // one-byte key length
    page[3] = key;
    page[4] = 1;  // one-byte value length
    page[5] = value;
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;
    const ssize_t n = ::write(fd, page.data(), page.size());
    const int close_result = ::close(fd);
    return n == static_cast<ssize_t>(page.size()) && close_result == 0;
}

bool CreateSparseSstable(const std::filesystem::path& path, size_t pages) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;
    const int truncate_result = ::ftruncate(
        fd, static_cast<off_t>(pages * kPageSize));
    const int close_result = ::close(fd);
    return truncate_result == 0 && close_result == 0;
}

bool WriteRefillBoundarySstable(const std::filesystem::path& path,
                                std::vector<uint8_t>* expected_key,
                                std::vector<uint8_t>* expected_value) {
    constexpr size_t kReadChunkPages = 256;
    constexpr size_t kPayloadPerPage = kPageSize - 2;
    constexpr size_t kChunkPayload = kReadChunkPages * kPayloadPerPage;
    // Three key-length bytes plus this key leave exactly one byte in the first
    // 1 MiB read chunk. A two-byte value-length varint therefore straddles the
    // refill, followed by a value that also spans it.
    const uint32_t key_size = static_cast<uint32_t>(kChunkPayload - 4);
    expected_key->assign(key_size, 0x4b);
    expected_value->assign(130, 0x56);

    std::vector<uint8_t> stream;
    stream.reserve(kChunkPayload + expected_value->size() + 16);
    auto append_varint = [&](uint32_t value) {
        uint8_t encoded[axiom::VARINT_MAX_BYTES]{};
        const size_t bytes = axiom::EncodeVarint(
            encoded, sizeof(encoded), value);
        if (bytes == 0) return false;
        stream.insert(stream.end(), encoded, encoded + bytes);
        return true;
    };
    if (!append_varint(key_size)) return false;
    stream.insert(stream.end(), expected_key->begin(), expected_key->end());
    if (!append_varint(static_cast<uint32_t>(expected_value->size())))
        return false;
    stream.insert(stream.end(), expected_value->begin(), expected_value->end());
    if (!append_varint(1)) return false;
    stream.push_back(0x2a);
    if (!append_varint(1)) return false;
    stream.push_back(0x7e);

    const size_t pages = (stream.size() + kPayloadPerPage - 1) /
                         kPayloadPerPage;
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return false;
    size_t consumed = 0;
    bool ok = true;
    for (size_t page_index = 0; page_index < pages; ++page_index) {
        std::array<uint8_t, kPageSize> page{};
        page[1] = 2;
        const size_t take = std::min(kPayloadPerPage,
                                     stream.size() - consumed);
        std::copy_n(stream.data() + consumed, take, page.data() + 2);
        consumed += take;
        if (::write(fd, page.data(), page.size()) !=
            static_cast<ssize_t>(page.size())) {
            ok = false;
            break;
        }
    }
    return ::close(fd) == 0 && ok;
}

}  // namespace

int main() {
    const std::filesystem::path data_dir =
        std::filesystem::temp_directory_path() /
        ("axiom-reader-seek-" + std::to_string(::getpid()));
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    } cleanup{data_dir};

    std::error_code error;
    std::filesystem::remove_all(data_dir, error);
    if (!std::filesystem::create_directories(data_dir, error) || error) {
        std::cerr << "cannot create test directory: " << error.message() << '\n';
        return 1;
    }

    const auto first = data_dir / "bucket-0-0000.sst";
    const auto target = data_dir / "bucket-0-0001.sst";
    const auto tail = data_dir / "bucket-0-0002.sst";
    if (!WriteSingleRecordSstable(first, 0x10, 0xa0) ||
        !WriteSingleRecordSstable(target, 0x20, 0xb0) ||
        !CreateSparseSstable(tail, kPagesPerSstable)) {
        std::cerr << "cannot create seek fixture\n";
        return 1;
    }

    // SortedRunReader does not consult vpmeta for stream layout, but Open
    // requires the image to cover every physically opened page.
    const auto vpmeta = data_dir / "bucket-0.vpmeta";
    const size_t total_pages = 2 + kPagesPerSstable;
    const int vpfd = ::open(vpmeta.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (vpfd < 0 || ::ftruncate(vpfd, static_cast<off_t>((total_pages + 7) / 8)) != 0 ||
        ::close(vpfd) != 0) {
        if (vpfd >= 0) ::close(vpfd);
        std::cerr << "cannot create vpmeta fixture\n";
        return 1;
    }

    // Metadata pages live in fixed 16384-page SST slots. The first SST is
    // short, so slot 1 page 0 is physical dense page 1, not dense page 16384.
    // The large sparse tail deliberately keeps dense page 16384 in range: the
    // old interpretation silently started near the end of the tail instead of
    // taking its out-of-range safety fallback.
    axiom::SortedRunReader reader;
    const std::vector<std::string> paths{
        first.string(), target.string(), tail.string()};
    if (!reader.Open(paths, vpmeta.string(), false, kPagesPerSstable, false)) {
        std::cerr << "cannot open seek fixture\n";
        return 1;
    }
    std::vector<uint8_t> key;
    std::vector<uint8_t> value;
    if (!reader.Next(key, value) || key != std::vector<uint8_t>{0x20} ||
        value != std::vector<uint8_t>{0xb0}) {
        std::cerr << "fixed-slot seek did not land on the target SST\n";
        return 1;
    }

    reader.Close();
    const auto refill = data_dir / "refill-boundary.sst";
    std::vector<uint8_t> expected_key;
    std::vector<uint8_t> expected_value;
    if (!WriteRefillBoundarySstable(refill, &expected_key, &expected_value) ||
        !reader.Open({refill.string()},
                     (data_dir / "deliberately-absent.vpmeta").string(),
                     false, 0, false)) {
        std::cerr << "cannot create/open refill-boundary fixture\n";
        return 1;
    }
    if (!reader.Next(key, value) || key != expected_key ||
        value != expected_value || !reader.LastValueSpannedPages()) {
        std::cerr << "record crossing a reader refill was decoded incorrectly\n";
        return 1;
    }
    if (!reader.Next(key, value) || key != std::vector<uint8_t>{0x2a} ||
        value != std::vector<uint8_t>{0x7e} || reader.Next(key, value)) {
        std::cerr << "reader lost framing after a refill-spanning record\n";
        return 1;
    }

    std::cout << "sorted-run fixed-slot seek test passed\n";
    return 0;
}
