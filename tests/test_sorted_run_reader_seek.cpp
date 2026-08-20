#include "sorted_run_reader.h"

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

    std::cout << "sorted-run fixed-slot seek test passed\n";
    return 0;
}
