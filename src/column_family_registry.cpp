#include "column_family_registry.h"
#include "storage_io.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <set>
#define XXH_INLINE_ALL
#include <xxhash.h>

namespace axiom {
namespace {
constexpr char kMagic[] = "AXCFREG4";
Status Error(const char* operation) {
    return Status::IOError(std::string(operation) + ": " + std::strerror(errno));
}
void Append64(std::vector<uint8_t>& bytes, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) bytes.push_back(static_cast<uint8_t>(value >> (8 * i)));
}
uint64_t Read64(const uint8_t* bytes) {
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i) value |= uint64_t{bytes[i]} << (8 * i);
    return value;
}
}

Status ColumnFamilyRegistry::Open(bool create_if_missing, bool error_if_exists, uint64_t default_ttl_seconds) {
    const auto path = directory_ + "/CFREGISTRY";
    const int fd = storage::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno != ENOENT) return Error("open CFREGISTRY");
        if (!create_if_missing) return Status::NotFound("CFREGISTRY does not exist");
        std::error_code error;
        for (const auto& entry : storage::fs::directory_iterator(directory_, error)) {
            if (entry.path().filename() != "CFREGISTRY.tmp")
                return Status::InvalidArgument("directory is not an empty public-API database");
        }
        if (error) return Status::FromError(error);
        entries = {{0, State::kLive, "default", {}, {}, default_ttl_seconds}};
        next_id = 1;
        return Persist();
    }
    if (error_if_exists) {
        storage::close(fd);
        return Status::InvalidArgument("database already exists");
    }
    struct stat info{};
    Status status;
    if (storage::fstat(fd, &info) != 0) status = Error("stat CFREGISTRY");
    else if (info.st_size < 32 || static_cast<uint64_t>(info.st_size) > SIZE_MAX)
        status = Status::Corruption("invalid CFREGISTRY length");
    std::vector<uint8_t> bytes;
    if (status.ok()) bytes.resize(static_cast<size_t>(info.st_size));
    for (size_t pos = 0; status.ok() && pos < bytes.size();) {
        const auto got = storage::read(fd, bytes.data() + pos, bytes.size() - pos);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) { status = got ? Error("read CFREGISTRY") : Status::Corruption("truncated CFREGISTRY"); break; }
        pos += static_cast<size_t>(got);
    }
    if (storage::close(fd) != 0 && status.ok()) status = Error("close CFREGISTRY");
    if (!status.ok()) return status;
    const bool legacy = std::memcmp(bytes.data(), "AXCFREG1", 8) == 0;
    const bool version2 = std::memcmp(bytes.data(), "AXCFREG2", 8) == 0;
    const bool version3 = std::memcmp(bytes.data(), "AXCFREG3", 8) == 0;
    if ((!legacy && !version2 && !version3 && std::memcmp(bytes.data(), kMagic, 8) != 0) ||
        Read64(bytes.data() + bytes.size() - 8) != XXH3_64bits(bytes.data(), bytes.size() - 8))
        return Status::Corruption("CFREGISTRY checksum or format mismatch");
    const uint64_t next = Read64(bytes.data() + 8), count = Read64(bytes.data() + 16);
    if (next == 0 || next > uint64_t{UINT32_MAX} + 1 || count == 0 || count > (bytes.size() - 32) / 17)
        return Status::Corruption("invalid CFREGISTRY counters");
    std::vector<Entry> decoded;
    std::set<std::string> names;
    size_t pos = 24;
    for (uint64_t i = 0; i < count; ++i) {
        if (bytes.size() - 8 - pos < 17) return Status::Corruption("truncated family entry");
        const uint64_t id = Read64(bytes.data() + pos);
        const auto state = static_cast<State>(bytes[pos + 8]);
        const uint64_t length = Read64(bytes.data() + pos + 9);
        pos += 17;
        if (id >= next || (!decoded.empty() && id <= decoded.back().id) ||
            static_cast<unsigned>(state) > static_cast<unsigned>(State::kDropped) ||
            length == 0 || length > bytes.size() - 8 - pos)
            return Status::Corruption("invalid family entry");
        std::string name(reinterpret_cast<const char*>(bytes.data() + pos), static_cast<size_t>(length));
        pos += static_cast<size_t>(length);
        if (state == State::kLive && !names.insert(name).second)
            return Status::Corruption("duplicate live column family name");
        std::string merge_operator;
        if (!legacy) {
            if (bytes.size() - 8 - pos < 8) return Status::Corruption("truncated merge binding");
            const uint64_t size = Read64(bytes.data() + pos); pos += 8;
            if (size > bytes.size() - 8 - pos || size > 1024)
                return Status::Corruption("invalid merge operator name");
            merge_operator.assign(reinterpret_cast<const char*>(bytes.data() + pos), static_cast<size_t>(size));
            pos += static_cast<size_t>(size);
        }
        std::string compaction_filter;
        if (!legacy && !version2) {
            if (bytes.size() - 8 - pos < 8) return Status::Corruption("truncated filter binding");
            const uint64_t size = Read64(bytes.data() + pos); pos += 8;
            if (size > bytes.size() - 8 - pos || size > 1024)
                return Status::Corruption("invalid compaction filter name");
            compaction_filter.assign(reinterpret_cast<const char*>(bytes.data() + pos), static_cast<size_t>(size));
            pos += static_cast<size_t>(size);
        }
        uint64_t ttl_seconds = 0;
        if (!legacy && !version2 && !version3) {
            if (bytes.size() - 8 - pos < 8) return Status::Corruption("truncated TTL binding");
            ttl_seconds = Read64(bytes.data() + pos); pos += 8;
            if (ttl_seconds > UINT64_MAX / 1000000u) return Status::Corruption("invalid TTL duration");
        }
        decoded.push_back({static_cast<uint32_t>(id), state, std::move(name),
                           std::move(merge_operator), std::move(compaction_filter), ttl_seconds});
    }
    if (pos != bytes.size() - 8 || decoded.front().id != 0 ||
        decoded.front().state != State::kLive || decoded.front().name != "default")
        return Status::Corruption("invalid default family or trailing registry bytes");
    entries = std::move(decoded);
    next_id = next;
    return Status::OK();
}

Status ColumnFamilyRegistry::Persist() {
    std::vector<uint8_t> bytes(kMagic, kMagic + 8);
    Append64(bytes, next_id); Append64(bytes, entries.size());
    for (const auto& entry : entries) {
        Append64(bytes, entry.id); bytes.push_back(static_cast<uint8_t>(entry.state));
        Append64(bytes, entry.name.size());
        bytes.insert(bytes.end(), entry.name.begin(), entry.name.end());
        Append64(bytes, entry.merge_operator.size());
        bytes.insert(bytes.end(), entry.merge_operator.begin(), entry.merge_operator.end());
        Append64(bytes, entry.compaction_filter.size());
        bytes.insert(bytes.end(), entry.compaction_filter.begin(), entry.compaction_filter.end());
        Append64(bytes, entry.ttl_seconds);
    }
    Append64(bytes, XXH3_64bits(bytes.data(), bytes.size()));
    const auto path = directory_ + "/CFREGISTRY", temporary = path + ".tmp";
    const int fd = storage::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return Error("create CFREGISTRY temporary");
    Status status;
    for (size_t pos = 0; pos < bytes.size();) {
        const auto written = storage::write(fd, bytes.data() + pos, bytes.size() - pos);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) { status = written ? Error("write CFREGISTRY") : Status::IOError("short CFREGISTRY write"); break; }
        pos += static_cast<size_t>(written);
    }
    if (status.ok() && storage::fsync(fd) != 0) status = Error("fsync CFREGISTRY");
    if (storage::close(fd) != 0 && status.ok()) status = Error("close CFREGISTRY temporary");
    if (!status.ok()) return status;
    if (storage::rename(temporary.c_str(), path.c_str()) != 0) return Error("publish CFREGISTRY");
    const int dir = storage::open(directory_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) return Error("open registry directory");
    if (storage::fsync(dir) != 0) status = Error("fsync registry directory");
    if (storage::close(dir) != 0 && status.ok()) status = Error("close registry directory");
    return status;
}

const ColumnFamilyRegistry::Entry* ColumnFamilyRegistry::Find(uint32_t id) const {
    const auto it = std::lower_bound(entries.begin(), entries.end(), id,
        [](const Entry& entry, uint32_t value) { return entry.id < value; });
    return it != entries.end() && it->id == id ? &*it : nullptr;
}
ColumnFamilyRegistry::Entry* ColumnFamilyRegistry::Find(uint32_t id) {
    return const_cast<Entry*>(static_cast<const ColumnFamilyRegistry*>(this)->Find(id));
}
std::string ColumnFamilyRegistry::Prefix(uint32_t id) {
    char bytes[5];
    size_t pos = sizeof(bytes);
    bytes[--pos] = static_cast<char>(id & 127);
    while (id >>= 7) bytes[--pos] = static_cast<char>((id & 127) | 128);
    return {bytes + pos, sizeof(bytes) - pos};
}
std::string ColumnFamilyRegistry::Limit(uint32_t id) {
    auto prefix = Prefix(id);
    // The terminal varint byte is at most 127, so this never carries.
    prefix.back() = static_cast<char>(static_cast<unsigned char>(prefix.back()) + 1);
    return prefix;
}
Status ColumnFamilyRegistry::DecodePrefix(Slice key, uint32_t* id, size_t* length) {
    uint64_t value = 0;
    for (size_t i = 0; i < key.size() && i < 5; ++i) {
        const uint8_t byte = static_cast<uint8_t>(key.data()[i]);
        value = (value << 7) | (byte & 127);
        if (!(byte & 128)) {
            if (value > UINT32_MAX || (i != 0 && (static_cast<uint8_t>(key.data()[0]) & 127) == 0)) break;
            *id = static_cast<uint32_t>(value); *length = i + 1;
            return Status::OK();
        }
    }
    return Status::Corruption("invalid column family key prefix");
}
} // namespace axiom
