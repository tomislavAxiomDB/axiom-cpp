#include "file_number_allocator.h"
#include "storage_io.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <utility>
#define XXH_INLINE_ALL
#include <xxhash.h>

namespace axiom {
namespace {
constexpr std::array<uint8_t, 8> kMagic{'A', 'X', 'F', 'N', 'U', 'M', '0', '1'};
// Version 2 also commits the database's checksummed-page capability. Every
// new run reserves a file number before creating output. Reusing that durable
// barrier avoids another control file/fsync, and pre-checksum binaries reject
// the new magic before routing recovery or orphan cleanup can mutate the DB.
constexpr std::array<uint8_t, 8> kChecksummedMagic{'A', 'X', 'F', 'N', 'U', 'M', '0', '2'};
constexpr size_t kBytes = 24;
void Put64(uint8_t* out, uint64_t value) {
    for (size_t i = 0; i < 8; ++i) out[i] = static_cast<uint8_t>(value >> (8 * i));
}
uint64_t Get64(const uint8_t* in) {
    uint64_t value = 0;
    for (size_t i = 0; i < 8; ++i) value |= uint64_t{in[i]} << (8 * i);
    return value;
}
std::error_code SystemError() { return {errno, std::system_category()}; }
std::error_code Corruption() { return std::make_error_code(std::errc::illegal_byte_sequence); }
std::error_code SyncDirectory(const std::string& path) {
    const int fd = storage::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return SystemError();
    const int result = storage::fsync(fd);
    const auto error = result == 0 ? std::error_code{} : SystemError();
    const int closed = storage::close(fd);
    return error ? error : closed == 0 ? std::error_code{} : SystemError();
}
} // namespace

FileNumberAllocator::FileNumberAllocator(std::string directory, uint64_t recovered_minimum)
    : directory_(std::move(directory)) {
    if (recovered_minimum == 0)
        throw std::system_error(std::make_error_code(std::errc::invalid_argument),
                                "invalid recovered file-number minimum");
    const std::string path = directory_ + '/' + kStateFile;
    const int fd = storage::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT && recovered_minimum == 1) return;
        throw std::system_error(errno == ENOENT ? Corruption() : SystemError(), path);
    }
    std::array<uint8_t, kBytes> bytes{};
    struct stat info{};
    std::error_code error;
    if (storage::fstat(fd, &info) != 0) error = SystemError();
    else if (info.st_size != static_cast<off_t>(bytes.size())) error = Corruption();
    for (size_t pos = 0; !error && pos < bytes.size();) {
        const ssize_t read = storage::pread(fd, bytes.data() + pos, bytes.size() - pos,
                                           static_cast<off_t>(pos));
        if (read < 0 && errno == EINTR) continue;
        if (read <= 0) { error = read == 0 ? Corruption() : SystemError(); break; }
        pos += static_cast<size_t>(read);
    }
    if (storage::close(fd) != 0 && !error) error = SystemError();
    if (error) throw std::system_error(error, path);
    const uint64_t reserved = Get64(bytes.data() + 8);
    if ((!std::equal(kMagic.begin(), kMagic.end(), bytes.begin()) &&
         !std::equal(kChecksummedMagic.begin(), kChecksummedMagic.end(), bytes.begin())) ||
        Get64(bytes.data() + 16) != XXH3_64bits(bytes.data(), 16) ||
        reserved < recovered_minimum || reserved == 0)
        throw std::system_error(Corruption(), path);
    // IDs below the durable high-water mark may have been issued before crash.
    // Reopening never resumes the unused tail of a prior process's reservation.
    next_ = reserved_before_ = reserved;
}

std::error_code FileNumberAllocator::Reserve(uint64_t next_before) {
    std::array<uint8_t, kBytes> bytes{};
    std::copy(kChecksummedMagic.begin(), kChecksummedMagic.end(), bytes.begin());
    Put64(bytes.data() + 8, next_before);
    Put64(bytes.data() + 16, XXH3_64bits(bytes.data(), 16));
    const std::string path = directory_ + '/' + kStateFile;
    const std::string temporary = path + ".tmp";
    const int fd = storage::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return SystemError();
    std::error_code error;
    for (size_t pos = 0; pos < bytes.size();) {
        const ssize_t written = storage::write(fd, bytes.data() + pos, bytes.size() - pos);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) {
            error = written == 0 ? std::make_error_code(std::errc::io_error) : SystemError();
            break;
        }
        pos += static_cast<size_t>(written);
    }
    if (!error && storage::fsync(fd) != 0) error = SystemError();
    if (storage::close(fd) != 0 && !error) error = SystemError();
    if (error) return error;
    if (storage::rename(temporary.c_str(), path.c_str()) != 0) return SystemError();
    return SyncDirectory(directory_);
}

uint64_t FileNumberAllocator::Allocate(std::error_code& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    error = failure_;
    if (error) return 0;
    if (next_ == reserved_before_) {
        if (reserved_before_ == UINT64_MAX) {
            error = std::make_error_code(std::errc::value_too_large);
            return 0;
        }
        const uint64_t end = reserved_before_ +
            std::min(kReservationSize, UINT64_MAX - reserved_before_);
        error = Reserve(end);
        if (error) { failure_ = error; return 0; }
        reserved_before_ = end;
    }
    return next_++;
}

std::error_code FileNumberAllocator::ValidateRecoveredMinimum(uint64_t minimum) {
    std::lock_guard<std::mutex> lock(mutex_);
    return minimum == 0 || minimum > next_ ? Corruption() : std::error_code{};
}

} // namespace axiom
