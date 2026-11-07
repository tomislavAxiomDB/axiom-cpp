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
    std::vector<uint8_t> buffer;
    uint64_t file_bytes = 0, begin = 0;
    size_t buffered = 0;
    explicit File(const std::string& path) : fd(storage::open(path.c_str(), O_RDONLY)) {
        if (fd < 0) throw std::system_error(errno, std::system_category(), path);
    }
    ~File() { storage::close(fd); }
    void Buffer(uint64_t size, size_t allowance) {
        file_bytes = size;
        // Page-aligned windows avoid rereading physical pages for every tiny
        // frame header/payload on the raw backend. Round down, never increase
        // the caller's existing workspace budget.
        buffer.resize((std::min<uint64_t>(size, allowance) / kPage) * kPage);
    }
    void Exact(uint8_t* out, size_t bytes, uint64_t offset) const {
        while (bytes) {
            const auto got = storage::pread(fd, out, bytes, offset);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) throw std::system_error(got < 0 ? errno : EIO,
                                                 std::system_category(), "read WAL");
            out += got; bytes -= got; offset += got;
        }
    }
    void ReadAt(uint8_t* out, size_t bytes, uint64_t offset) {
        if (buffer.empty()) { Exact(out, bytes, offset); return; }
        while (bytes) {
            if (offset < begin || offset - begin >= buffered) {
                if (offset >= file_bytes)
                    throw std::system_error(EIO, std::system_category(), "read WAL");
                begin = offset - offset % kPage;
                buffered = std::min<uint64_t>(buffer.size(), file_bytes - begin);
                Exact(buffer.data(), buffered, begin);
            }
            const size_t at = offset - begin;
            const size_t count = std::min(bytes, buffered - at);
            std::memcpy(out, buffer.data() + at, count);
            out += count; offset += count; bytes -= count;
        }
    }
};
// A damaged length cannot be trusted to locate the next frame. On the error
// path only, scan the suffix with a fixed workspace and overlapping reads.
// Even a header embedded in a value causes conservative refusal: never discard
// a later recognizable frame in order to make Open succeed.
bool HasLaterFrame(File& file, uint64_t offset, uint64_t size) {
    std::array<uint8_t, kPage + kHeader - 1> bytes{};
    while (size - offset >= kHeader) {
        const size_t count = std::min<uint64_t>(bytes.size(), size - offset);
        file.ReadAt(bytes.data(), count, offset);
        for (size_t i = 0; i + kHeader <= count; ++i) {
            const auto kind = Load64(bytes.data() + i);
            if ((kind == kBatchMagic || kind == kPointMagic) &&
                Load64(bytes.data() + i + 24) == Checksum(bytes.data() + i, 24)) return true;
        }
        offset += count - (kHeader - 1);
    }
    return false;
}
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
            const std::function<void(uint64_t, const WriteBatch&)>& apply,
            bool tolerate_corrupted_tail) {
    return Read(path, maximum_payload, apply, tolerate_corrupted_tail, 0);
}
Result Read(const std::string& path, size_t maximum_payload,
            const std::function<void(uint64_t, const WriteBatch&)>& apply,
            bool tolerate_corrupted_tail, size_t read_buffer_bytes) {
    File file(path);
    struct stat info{};
    if (storage::fstat(file.fd, &info) != 0)
        throw std::system_error(errno, std::system_category(), path);
    if (info.st_size < 0) Corrupt(path, "negative WAL file length");
    const uint64_t size = info.st_size;
    file.Buffer(size, read_buffer_bytes);
    Result result;
    result.file_bytes = size;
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
    result.valid_bytes = kPage;
    const auto tail = [&](uint64_t offset, const char* why) {
        if (!tolerate_corrupted_tail || HasLaterFrame(file, offset + 1, size))
            Corrupt(path, why);
        result.incomplete_tail = true;
    };
    std::vector<uint8_t> payload;
    for (uint64_t offset = kPage; offset < size;) {
        const size_t available = std::min<uint64_t>(kHeader, size - offset);
        file.ReadAt(page.data(), available, offset);
        // An fsync point zero-pads to the next page boundary, which may be as
        // little as one byte away. Test zeros only up to that boundary: a
        // frame's first byte (its magic) is never zero, while an 8-byte test
        // reached into the next page's frame and refused valid recoveries.
        const size_t to_boundary = std::min<uint64_t>(kPage - offset % kPage, size - offset);
        if (std::all_of(page.begin(), page.begin() + std::min<size_t>({8, available, to_boundary}),
                        [](uint8_t b) { return b == 0; })) {
            const size_t padding = to_boundary;
            file.ReadAt(page.data(), padding, offset);
            if (!std::all_of(page.begin(), page.begin() + padding, [](uint8_t b) { return b == 0; })) {
                tail(offset, "nonzero WAL page padding"); break;
            }
            offset += padding; result.valid_bytes = offset; continue;
        }
        if (available < kHeader) { result.incomplete_tail = true; break; }
        const uint64_t kind = Load64(page.data()), bytes = Load64(page.data() + 8);
        const uint64_t first = Load64(page.data() + 16);
        if (Load64(page.data() + 24) != Checksum(page.data(), 24)) {
            tail(offset, "WAL frame header checksum"); break;
        }
        if (kind != kBatchMagic && kind != kPointMagic)
            Corrupt(path, "unknown checksummed WAL frame type");
        if (bytes > maximum_payload || bytes > SIZE_MAX - kTrailer || first > kMaxRecordSequence)
            Corrupt(path, "WAL frame exceeds write limits");
        if (bytes + kTrailer > size - offset - kHeader) {
            if (tolerate_corrupted_tail && HasLaterFrame(file, offset + 1, size))
                Corrupt(path, "incomplete WAL frame precedes a valid frame");
            result.incomplete_tail = true; break;
        }
        payload.resize(bytes + kTrailer);
        file.ReadAt(payload.data(), payload.size(), offset + kHeader);
        if (Load64(payload.data() + bytes) != Checksum(payload.data(), bytes)) {
            tail(offset, "WAL payload checksum"); break;
        }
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
        result.valid_bytes = offset;
    }
    return result;
}
} // namespace axiom::wal_frame
