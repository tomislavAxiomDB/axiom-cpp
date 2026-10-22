#include "wal_frame.h"
#include "record_format.h"
#include "storage_io.h"
#define XXH_INLINE_ALL
#include "xxhash.h"
#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <system_error>
#include <sys/stat.h>

namespace axiom::wal_frame {
uint64_t Load64(const uint8_t* bytes) {
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i) value |= uint64_t(bytes[i]) << (8 * i);
    return value;
}
void Store64(uint8_t* bytes, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) bytes[i] = static_cast<uint8_t>(value >> (8 * i));
}
uint64_t Checksum(const void* bytes, size_t size) { return XXH3_64bits(bytes, size); }
std::array<uint8_t, kHeader> Header(uint64_t kind, size_t bytes, uint64_t first) {
    std::array<uint8_t, kHeader> header{};
    Store64(header.data(), kind); Store64(header.data() + 8, bytes);
    Store64(header.data() + 16, first);
    Store64(header.data() + 24, Checksum(header.data(), 24));
    return header;
}
namespace {
[[noreturn]] void Corrupt(const std::string& path, const char* why) {
    throw std::system_error(std::make_error_code(std::errc::illegal_byte_sequence),
                            path + ": " + why);
}
struct File {
    int fd;
    explicit File(const std::string& path) : fd(storage::open(path.c_str(), O_RDONLY)) {
        if (fd < 0) throw std::system_error(errno, std::system_category(), path);
    }
    ~File() { storage::close(fd); }
    void ReadAt(uint8_t* out, size_t bytes, uint64_t offset) const {
        while (bytes) {
            const auto got = storage::pread(fd, out, bytes, offset);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) throw std::system_error(got < 0 ? errno : EIO,
                                                 std::system_category(), "read WAL");
            out += got; bytes -= got; offset += got;
        }
    }
};
bool Field(const uint8_t*& at, const uint8_t* end, Slice* field) {
    uint32_t length = 0;
    for (unsigned i = 0; i < 5 && at != end; ++i) {
        const uint8_t next = *at++;
        if ((i == 0 && next == 0x80) || length > (UINT32_MAX >> 7)) return false;
        length = (length << 7) | (next & 127);
        if (!(next & 128)) {
            if (length > size_t(end - at)) return false;
            *field = {at, length}; at += length; return true;
        }
    }
    return false;
}
}
bool IsFramed(const std::string& path) {
    File file(path);
    uint8_t magic[8]{};
    const auto got = storage::pread(file.fd, magic, sizeof magic, 0);
    if (got < 0) throw std::system_error(errno, std::system_category(), path);
    return got == sizeof magic && Load64(magic) == kFileMagic;
}
Result Read(const std::string& path, size_t maximum_payload,
            const std::function<void(uint64_t, const WriteBatch&)>& apply) {
    File file(path);
    struct stat info{};
    if (storage::fstat(file.fd, &info) != 0)
        throw std::system_error(errno, std::system_category(), path);
    const uint64_t size = info.st_size;
    Result result;
    if (size < kPage) {
        std::array<uint8_t, 8> magic{};
        if (size < magic.size()) Corrupt(path, "incomplete WAL file magic");
        file.ReadAt(magic.data(), magic.size(), 0);
        if (Load64(magic.data()) != kFileMagic) Corrupt(path, "WAL file magic");
        result.incomplete_tail = true;
        return result; // No record can follow an incomplete new-file header.
    }
    std::array<uint8_t, kPage> page{};
    file.ReadAt(page.data(), page.size(), 0);
    if (Load64(page.data()) != kFileMagic || Load64(page.data() + 8) != kPage ||
        Load64(page.data() + 24) != Checksum(page.data(), 24))
        Corrupt(path, "WAL file header checksum");
    std::vector<uint8_t> payload;
    for (uint64_t offset = kPage; offset < size;) {
        const size_t available = std::min<uint64_t>(kHeader, size - offset);
        file.ReadAt(page.data(), available, offset);
        if (std::all_of(page.begin(), page.begin() + std::min<size_t>(8, available),
                        [](uint8_t b) { return b == 0; })) {
            const size_t padding = std::min<uint64_t>(kPage - offset % kPage, size - offset);
            file.ReadAt(page.data(), padding, offset);
            if (!std::all_of(page.begin(), page.begin() + padding, [](uint8_t b) { return b == 0; }))
                Corrupt(path, "nonzero WAL page padding");
            offset += padding; continue;
        }
        if (available < kHeader) { result.incomplete_tail = true; break; }
        const uint64_t kind = Load64(page.data()), bytes = Load64(page.data() + 8);
        const uint64_t first = Load64(page.data() + 16);
        if ((kind != kBatchMagic && kind != kPointMagic) ||
            Load64(page.data() + 24) != Checksum(page.data(), 24))
            Corrupt(path, "WAL frame header checksum or type");
        if (bytes > maximum_payload || bytes > SIZE_MAX - kTrailer || first > kMaxRecordSequence)
            Corrupt(path, "WAL frame exceeds write limits");
        if (bytes + kTrailer > size - offset - kHeader) {
            result.incomplete_tail = true; break;
        }
        payload.resize(bytes + kTrailer);
        file.ReadAt(payload.data(), payload.size(), offset + kHeader);
        if (Load64(payload.data() + bytes) != Checksum(payload.data(), bytes))
            Corrupt(path, "WAL payload checksum");
        WriteBatch batch;
        Status status;
        if (kind == kBatchMagic) status = batch.SetContents({payload.data(), size_t(bytes)});
        else {
            if (bytes < 10) Corrupt(path, "short WAL point record");
            const uint64_t packed = Load64(payload.data());
            const auto type = RecordKind(packed);
            const uint8_t* at = payload.data() + 8;
            const uint8_t* end = payload.data() + bytes;
            Slice key, value;
            if (RecordSequence(packed) != first || !Field(at, end, &key) ||
                !Field(at, end, &value) || at != end ||
                (IsDeletion(type) && !value.empty())) Corrupt(path, "invalid WAL point record");
            if (type == RecordType::kPut) status = batch.Put(key, value);
            else if (type == RecordType::kDelete) status = batch.Delete(key);
            else if (type == RecordType::kMerge) status = batch.Merge(key, value);
            else Corrupt(path, "unknown WAL point operation");
        }
        if (!status.ok() || batch.Count() == 0 || batch.Count() - 1 > kMaxRecordSequence - first)
            Corrupt(path, "invalid WAL batch");
        result.first = std::min(result.first, first);
        result.last = std::max(result.last, first + batch.Count() - 1);
        ++result.frames;
        if (apply) apply(first, batch);
        offset += kHeader + bytes + kTrailer;
    }
    return result;
}
} // namespace axiom::wal_frame
