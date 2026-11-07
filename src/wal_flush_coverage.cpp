#include "wal_flush_coverage.h"
#include "wal_frame.h"
#include "record_format.h"
#include "storage_io.h"
#include "io_retry.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <fcntl.h>
#include <utility>
#define XXH_INLINE_ALL
#include <xxhash.h>

namespace axiom {
namespace {
constexpr std::array<uint8_t, 8> kMagic{'A', 'X', 'W', 'F', 'L', 'S', '0', '1'};
constexpr size_t kStateBytes = kMagic.size() + 2 * sizeof(uint64_t);

struct Fd {
    int value;
    ~Fd() { if (value >= 0) storage::close(value); }
};
[[noreturn]] void IoError(const std::string& operation) {
    throw std::system_error(errno, std::system_category(), operation);
}
[[noreturn]] void Corrupt(const std::string& path) {
    throw std::system_error(std::make_error_code(std::errc::illegal_byte_sequence), path);
}
uint64_t Get64(const uint8_t* in) {
    uint64_t value = 0;
    for (size_t i = 0; i < sizeof(value); ++i) value |= uint64_t{in[i]} << (8 * i);
    return value;
}
void Put64(uint8_t* out, uint64_t value) {
    for (size_t i = 0; i < sizeof(value); ++i) out[i] = static_cast<uint8_t>(value >> (8 * i));
}
void SyncDirectory(const std::string& directory) {
    Fd fd{storage::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (fd.value < 0 || storage::fsync(fd.value) != 0) IoError("sync WAL coverage directory");
}

// No key/value allocation and no whole-log image. The buffer uses the existing
// WAL serialization budget; bytes are consumed in physical file order.
class LogReader {
public:
    LogReader(const std::string& path, size_t buffer_bytes)
        : fd_{storage::open(path.c_str(), O_RDONLY | O_CLOEXEC)},
          buffer_(std::max(buffer_bytes, sizeof(uint64_t))) {
        if (fd_.value < 0) IoError("open retained WAL: " + path);
        struct stat info{};
        if (storage::fstat(fd_.value, &info) != 0) IoError("stat retained WAL: " + path);
        if (info.st_size < 0) Corrupt(path);
        remaining_ = static_cast<uint64_t>(info.st_size);
    }
    uint64_t remaining() const { return remaining_; }
    bool Read(uint8_t* out, uint64_t count) {
        if (count > remaining_) return false;
        while (count != 0) {
            if (position_ == end_) {
                ssize_t got;
                do { got = storage::read(fd_.value, buffer_.data(), buffer_.size()); }
                while (got < 0 && errno == EINTR);
                if (got < 0) IoError("read retained WAL");
                if (got == 0) return false;
                position_ = 0;
                end_ = static_cast<size_t>(got);
            }
            const size_t take = static_cast<size_t>(std::min<uint64_t>(count, end_ - position_));
            if (out) {
                std::copy_n(buffer_.data() + position_, take, out);
                out += take;
            }
            position_ += take;
            remaining_ -= take;
            count -= take;
        }
        return true;
    }
    bool Length(uint32_t& value) {
        value = 0;
        for (size_t i = 0; i < VARINT_MAX_BYTES; ++i) {
            uint8_t byte;
            if (!Read(&byte, 1) || value > (UINT32_MAX >> 7)) return false;
            value = (value << 7) | (byte & 127);
            if ((byte & 128) == 0) return true;
        }
        return false;
    }
private:
    Fd fd_;
    std::vector<uint8_t> buffer_;
    size_t position_ = 0, end_ = 0;
    uint64_t remaining_ = 0;
};

bool LogIsCovered(const std::string& path, uint64_t before, size_t buffer_bytes) {
    LogReader reader(path, buffer_bytes);
    if (reader.remaining() == 0) return true;
    if (before == 0) return false;
    std::array<uint8_t, sizeof(uint64_t)> bytes{};
    if (!reader.Read(bytes.data(), bytes.size())) return false;
    const uint64_t first = Get64(bytes.data());
    if (first >= before) return false;
    uint64_t maximum = 0;
    bool have_record = false;
    while (reader.remaining() != 0) {
        const bool possible_footer = reader.remaining() == 2 * sizeof(uint64_t);
        if (!reader.Read(bytes.data(), bytes.size())) return false;
        const uint64_t packed = Get64(bytes.data());
        if (possible_footer && have_record && packed == first) {
            // A footer is recognized only at a decoded record boundary, and
            // must exactly repeat the header and the maximum of ALL records.
            if (!reader.Read(bytes.data(), bytes.size())) return false;
            return Get64(bytes.data()) == maximum;
        }
        const auto kind = RecordKind(packed);
        const uint64_t sequence = RecordSequence(packed);
        if (static_cast<uint8_t>(kind) > 3 || sequence >= before ||
            (!have_record && sequence != first)) return false;
        uint32_t key_bytes, value_bytes;
        if (!reader.Length(key_bytes) || !reader.Read(nullptr, key_bytes) ||
            !reader.Length(value_bytes) || (IsDeletion(kind) && value_bytes != 0) ||
            !reader.Read(nullptr, value_bytes)) return false;
        maximum = std::max(maximum, sequence);
        have_record = true;
    }
    return have_record; // an abrupt exit need not have written a footer
}
} // namespace

WalFlushCoverage::WalFlushCoverage(std::string directory) : directory_(std::move(directory)) {
    const std::string path = directory_ + '/' + kStateFile;
    Fd fd{storage::open(path.c_str(), O_RDONLY | O_CLOEXEC)};
    if (fd.value < 0) {
        if (errno == ENOENT) return;
        IoError("open WAL flush coverage");
    }
    std::array<uint8_t, kStateBytes> bytes{};
    struct stat info{};
    if (storage::fstat(fd.value, &info) != 0) IoError("stat WAL flush coverage");
    if (info.st_size != static_cast<off_t>(bytes.size())) Corrupt(path);
    for (size_t position = 0; position < bytes.size();) {
        const ssize_t got = storage::read(fd.value, bytes.data() + position, bytes.size() - position);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) IoError("read WAL flush coverage");
        if (got == 0) Corrupt(path);
        position += static_cast<size_t>(got);
    }
    covered_before_ = Get64(bytes.data() + kMagic.size());
    if (!std::equal(kMagic.begin(), kMagic.end(), bytes.begin()) ||
        Get64(bytes.data() + kStateBytes - sizeof(uint64_t)) != XXH3_64bits(bytes.data(), kStateBytes - sizeof(uint64_t)) ||
        covered_before_ > kMaxRecordSequence + 1) Corrupt(path);
}

void WalFlushCoverage::Publish(uint64_t before) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (before <= covered_before_) return;
    if (before > kMaxRecordSequence + 1) Corrupt("invalid WAL coverage bound");
    if (InjectIoFailure("wal-flush-coverage")) IoError("publish WAL flush coverage");
    std::array<uint8_t, kStateBytes> bytes{};
    std::copy(kMagic.begin(), kMagic.end(), bytes.begin());
    Put64(bytes.data() + kMagic.size(), before);
    Put64(bytes.data() + kStateBytes - sizeof(uint64_t), XXH3_64bits(bytes.data(), kStateBytes - sizeof(uint64_t)));
    const std::string path = directory_ + '/' + kStateFile, temporary = path + ".tmp";
    Fd fd{storage::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)};
    if (fd.value < 0) IoError("create WAL flush coverage");
    for (size_t position = 0; position < bytes.size();) {
        const ssize_t written = storage::write(fd.value, bytes.data() + position, bytes.size() - position);
        if (written < 0 && errno == EINTR) continue;
        if (written < 0) IoError("write WAL flush coverage");
        if (written == 0) { errno = EIO; IoError("write WAL flush coverage"); }
        position += static_cast<size_t>(written);
    }
    if (storage::fsync(fd.value) != 0) IoError("sync WAL flush coverage");
    if (storage::close(std::exchange(fd.value, -1)) != 0) IoError("close WAL flush coverage");
    if (storage::rename(temporary.c_str(), path.c_str()) != 0) IoError("publish WAL flush coverage");
    SyncDirectory(directory_);
    covered_before_ = before;
}

std::vector<std::string> WalFlushCoverage::ValidateRetainedLogs(size_t read_buffer_bytes,
    std::vector<std::string>* replay, size_t maximum_payload, TailRepair* repair) const {
    std::vector<std::string> logs, paths;
    std::string newest;
    uint64_t newest_id = 0;
    std::error_code error;
    if (repair) *repair = {};
    // Directory order is unspecified, and lexical order puts wal-10 before
    // wal-9. A successor, even an empty one, seals every predecessor's tail.
    for (const auto& entry : storage::fs::directory_iterator(directory_, error)) {
        if (entry.path().extension() != ".wal") continue;
        const std::string path = entry.path().string();
        const std::string name = entry.path().filename().string();
        if (name.size() < 9 || name.compare(0, 4, "wal-") != 0) Corrupt(path);
        const char* begin = name.data() + 4;
        const char* end = name.data() + name.size() - 4;
        uint64_t id = 0;
        const auto parsed = std::from_chars(begin, end, id);
        if (parsed.ec != std::errc{} || parsed.ptr != end || id == UINT64_MAX ||
            (end - begin > 1 && *begin == '0')) Corrupt(path);
        if (newest.empty() || id > newest_id) { newest = path; newest_id = id; }
        paths.push_back(path);
    }
    if (error) throw std::system_error(error, "scan retained WALs");
    for (const auto& path : paths) {
        if (wal_frame::IsFramed(path)) {
            const auto result = wal_frame::Read(path, maximum_payload ? maximum_payload : read_buffer_bytes,
                                                 {}, repair && path == newest, read_buffer_bytes);
            if (result.incomplete_tail) {
                if (path != newest) Corrupt(path + ": incomplete sealed WAL");
                if (repair) *repair = {path, result.file_bytes, result.valid_bytes};
            }
            if (result.frames == 0 || result.last < covered_before_) logs.push_back(path);
            else if (replay) replay->push_back(path);
            else throw std::system_error(std::make_error_code(std::errc::operation_not_supported),
                                         "WAL replay required: " + path);
            continue;
        }
        if (!LogIsCovered(path, covered_before_, read_buffer_bytes))
            throw std::system_error(std::make_error_code(std::errc::operation_not_supported),
                "WAL record replay is required before opening retained log: " + path);
        logs.push_back(path);
    }
    return logs;
}

void WalFlushCoverage::RepairTail(const TailRepair& repair) const {
    if (repair.path.empty()) return;
    Fd fd{storage::open(repair.path.c_str(), O_RDWR | O_CLOEXEC)};
    if (fd.value < 0) IoError("open WAL tail for repair");
    struct stat info{};
    if (storage::fstat(fd.value, &info) != 0) IoError("stat WAL tail for repair");
    if (info.st_size < 0 || uint64_t(info.st_size) != repair.original_bytes ||
        repair.valid_bytes > repair.original_bytes)
        Corrupt(repair.path + ": WAL changed after recovery validation");
    if (storage::ftruncate(fd.value, static_cast<off_t>(repair.valid_bytes)) != 0)
        IoError("truncate torn WAL tail");
    if (storage::fsync(fd.value) != 0) IoError("sync repaired WAL tail");
    if (storage::close(std::exchange(fd.value, -1)) != 0) IoError("close repaired WAL tail");
    SyncDirectory(directory_);
}

void WalFlushCoverage::RetireCoveredLogs(const std::vector<std::string>& logs) const {
    for (const std::string& path : logs)
        if (storage::unlink(path.c_str()) != 0) IoError("retire covered WAL: " + path);
    if (!logs.empty()) SyncDirectory(directory_);
}
} // namespace axiom
