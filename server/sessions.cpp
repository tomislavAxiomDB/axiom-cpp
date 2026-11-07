#include "sessions.h"

#include <openssl/sha.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace axiom::server {
namespace {
using Digest = std::array<unsigned char, SHA256_DIGEST_LENGTH>;
constexpr std::string_view kSidecarMagic = "AXIOM-SERVER-IDENTITY-1\n";
constexpr std::string_view kMarkerKey = "schema";
constexpr std::string_view kRecordMagic("AXSESS\0\1", 8);
constexpr size_t kRecordFixedBytes = 8 + 8 + 8 + 8 + 1 + 4 + SHA256_DIGEST_LENGTH;
constexpr size_t kSidecarBytes = kSidecarMagic.size() + 33 + 65 + 65;
constexpr std::string_view kNamespacePendingKey = "namespace/pending";
constexpr std::string_view kNamespaceMagic("AXNSOP\0\1", 8);
constexpr size_t kNamespaceFixedBytes = 8 + 1 + 4 + 8 + 4 + 4 + 4 + SHA256_DIGEST_LENGTH;

Status Io() { return Status::FromError({errno ? errno : EIO, std::system_category()}); }
Status Unknown() { return Status::NotFound("unknown, expired or closed session"); }
Status Stopping() { return Status::ShutdownInProgress("session store is stopping"); }

template<class Function> Status Guard(Function&& function) noexcept {
    try { return function(); }
    catch (const std::system_error& error) {
        try { return Status::FromError(error.code()); }
        catch (...) { return {Status::Code::kIOError}; }
    } catch (...) { return {Status::Code::kIncomplete}; }
}

struct File {
    int fd = -1;
    explicit File(int value) : fd(value) {}
    ~File() { if (fd >= 0) ::close(fd); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
};

bool Hex(std::string_view text, size_t size) {
    return text.size() == size && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}
std::string ToHex(const unsigned char* data, size_t bytes) {
    std::string result(bytes * 2, '0');
    for (size_t i = 0; i < bytes; ++i) {
        result[2 * i] = "0123456789abcdef"[data[i] >> 4];
        result[2 * i + 1] = "0123456789abcdef"[data[i] & 15];
    }
    return result;
}
Digest Hash(std::string_view bytes) {
    Digest result{};
    if (!SHA256(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), result.data()))
        throw std::runtime_error("SHA-256 failed");
    return result;
}
std::string RandomId() {
    std::array<unsigned char, 32> bytes{};
    for (size_t at = 0; at < bytes.size();) {
        const auto count = ::getrandom(bytes.data() + at, bytes.size() - at, 0);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) throw std::system_error(errno ? errno : EIO, std::system_category(), "session random identity");
        at += static_cast<size_t>(count);
    }
    return ToHex(bytes.data(), bytes.size());
}
uint64_t Now() {
    const auto value = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    if (value <= 0) throw std::runtime_error("invalid server wall clock");
    return static_cast<uint64_t>(value);
}

Status ReadExactFile(int directory, const char* name, size_t expected,
                     std::string* output, bool* found) {
    File file(::openat(directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (file.fd < 0) {
        if (errno == ENOENT) { *found = false; return {}; }
        return Io();
    }
    *found = true;
    struct stat info{};
    if (::fstat(file.fd, &info) != 0) return Io();
    if (!S_ISREG(info.st_mode) || info.st_size < 0 || static_cast<uint64_t>(info.st_size) != expected)
        return Status::Corruption("invalid server identity metadata length or type");
    std::string bytes(expected, '\0');
    for (size_t at = 0; at < bytes.size();) {
        const auto count = ::read(file.fd, bytes.data() + at, bytes.size() - at);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) return Io();
        if (!count) return Status::Corruption("truncated server identity metadata");
        at += static_cast<size_t>(count);
    }
    *output = std::move(bytes);
    return {};
}

std::string Sidecar(std::string_view database_id, std::string_view owner) {
    std::string result(kSidecarMagic);
    result += database_id; result += '\n'; result += owner; result += '\n';
    const auto checksum = Hash(result);
    result += ToHex(checksum.data(), checksum.size()); result += '\n';
    return result;
}
Status ParseSidecar(std::string_view bytes, std::string_view database_id, std::string* owner) {
    if (bytes.size() != kSidecarBytes || bytes.substr(0, kSidecarMagic.size()) != kSidecarMagic)
        return Status::Corruption("unknown server identity metadata format");
    bytes.remove_prefix(kSidecarMagic.size());
    if (bytes.substr(0, 32) != database_id || bytes[32] != '\n' ||
        !Hex(bytes.substr(33, 64), 64) || bytes[97] != '\n' || bytes[162] != '\n')
        return Status::Corruption("server identity does not match database IDENTITY");
    const std::string candidate(bytes.substr(33, 64));
    if (Sidecar(database_id, candidate) != std::string(kSidecarMagic) + std::string(bytes))
        return Status::Corruption("server identity metadata checksum mismatch");
    *owner = candidate;
    return {};
}
Status WriteSidecar(int directory, std::string_view bytes) {
    const std::string temporary = std::string(SessionStore::kIdentityFile) + ".tmp." + RandomId();
    File file(::openat(directory, temporary.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (file.fd < 0) return Io();
    struct Cleanup {
        int directory; const std::string& name;
        ~Cleanup() { ::unlinkat(directory, name.c_str(), 0); }
    } cleanup{directory, temporary};
    for (size_t at = 0; at < bytes.size();) {
        const auto count = ::write(file.fd, bytes.data() + at, bytes.size() - at);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return Io();
        at += static_cast<size_t>(count);
    }
    if (::fsync(file.fd) != 0) return Io();
    // linkat is atomic and refuses an existing destination. The immutable
    // ownership file can never be silently overwritten by another bootstrap.
    if (::linkat(directory, temporary.c_str(), directory, SessionStore::kIdentityFile, 0) != 0) return Io();
    if (::unlinkat(directory, temporary.c_str(), 0) != 0) return Io();
    return ::fsync(directory) == 0 ? Status{} : Io();
}

void Put64(std::string& bytes, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) bytes += static_cast<char>(value >> (i * 8));
}
void Put32(std::string& bytes, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) bytes += static_cast<char>(value >> (i * 8));
}
uint64_t Get64(std::string_view& bytes) {
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i) value |= uint64_t{static_cast<unsigned char>(bytes[i])} << (i * 8);
    bytes.remove_prefix(8); return value;
}
uint32_t Get32(std::string_view& bytes) {
    uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) value |= uint32_t{static_cast<unsigned char>(bytes[i])} << (i * 8);
    bytes.remove_prefix(4); return value;
}
struct Record {
    std::string principal;
    uint64_t created = 0, expires = 0, number = 0;
    bool sync = false;
    Digest digest{};
};
std::string Encode(const Record& record) {
    std::string bytes(kRecordMagic);
    bytes.reserve(kRecordFixedBytes + record.principal.size());
    Put64(bytes, record.created); Put64(bytes, record.expires); Put64(bytes, record.number);
    bytes += record.sync ? '\1' : '\0';
    Put32(bytes, static_cast<uint32_t>(record.principal.size()));
    bytes.append(reinterpret_cast<const char*>(record.digest.data()), record.digest.size());
    bytes += record.principal;
    return bytes;
}
Status Decode(std::string_view bytes, const SessionConfig& config, Record* output) {
    if (bytes.size() < kRecordFixedBytes || bytes.size() - kRecordFixedBytes > config.max_request_bytes ||
        bytes.substr(0, kRecordMagic.size()) != kRecordMagic)
        return Status::Corruption("invalid session record format or configured size");
    bytes.remove_prefix(kRecordMagic.size());
    Record record;
    record.created = Get64(bytes); record.expires = Get64(bytes); record.number = Get64(bytes);
    if (bytes.front() != '\0' && bytes.front() != '\1') return Status::Corruption("invalid session durability");
    record.sync = bytes.front() == '\1'; bytes.remove_prefix(1);
    const auto principal_size = Get32(bytes);
    std::memcpy(record.digest.data(), bytes.data(), record.digest.size()); bytes.remove_prefix(record.digest.size());
    if (principal_size == 0 || principal_size != bytes.size() || bytes.find('\0') != std::string_view::npos ||
        record.created == 0 || record.expires <= record.created ||
        (record.number == 0 && (record.sync || record.digest != Digest{})))
        return Status::Corruption("invalid session descriptor or receipt");
    record.principal.assign(bytes);
    *output = std::move(record);
    return {};
}
std::string Key(std::string_view id) { return "session/" + std::string(id); }

bool Uncertain(const Status& status) {
    return status.IsIOError() || status.IsCorruption() || status.code() == Status::Code::kIncomplete;
}

Status NamespaceArguments(NamespaceOperation operation, std::string_view name,
                          uint32_t drop_id, uint64_t ttl) {
    if (name.empty() || name == "default" || name.find('\0') != std::string_view::npos ||
        SessionStore::IsInternalNamespace(name) || name.size() > UINT32_MAX)
        return Status::InvalidArgument("invalid or reserved namespace name");
    if (operation == NamespaceOperation::Create) {
        if (drop_id || ttl > UINT64_MAX / 1000000u)
            return Status::InvalidArgument("invalid namespace creation options");
    } else if (operation == NamespaceOperation::Drop) {
        if (!drop_id || ttl) return Status::InvalidArgument("drop requires a nonzero namespace id and zero TTL");
    } else return Status::InvalidArgument("unknown namespace operation");
    return {};
}
std::string NamespaceCanonical(NamespaceOperation operation, std::string_view name,
                               uint32_t drop_id, uint64_t ttl) {
    std::string bytes("axiom-namespace-v1");
    bytes.push_back(static_cast<char>(operation));
    Put32(bytes, drop_id); Put64(bytes, ttl); Put32(bytes, static_cast<uint32_t>(name.size()));
    bytes.append(name);
    return bytes;
}
struct NamespaceIntent {
    NamespaceOperation operation{};
    uint32_t target_id = 0;
    uint64_t ttl = 0;
    std::string name, receipt_key, receipt_value;
};
std::string EncodeIntent(const NamespaceIntent& intent) {
    std::string bytes(kNamespaceMagic);
    bytes.push_back(static_cast<char>(intent.operation));
    Put32(bytes, intent.target_id); Put64(bytes, intent.ttl);
    for (const auto* text : {&intent.name, &intent.receipt_key, &intent.receipt_value}) {
        if (text->size() > UINT32_MAX) throw std::length_error("namespace intent field too large");
        Put32(bytes, static_cast<uint32_t>(text->size()));
    }
    bytes += intent.name; bytes += intent.receipt_key; bytes += intent.receipt_value;
    const auto checksum = Hash(bytes);
    bytes.append(reinterpret_cast<const char*>(checksum.data()), checksum.size());
    return bytes;
}
Status DecodeIntent(std::string_view bytes, const SessionConfig& config, NamespaceIntent* output) {
    const uint64_t maximum = kNamespaceFixedBytes + uint64_t{config.max_request_bytes} * 2 +
                             kRecordFixedBytes + 8 + 64;
    if (bytes.size() < kNamespaceFixedBytes || bytes.size() > maximum ||
        bytes.substr(0, kNamespaceMagic.size()) != kNamespaceMagic)
        return Status::Corruption("invalid namespace intent format or length");
    const auto payload = bytes.substr(0, bytes.size() - SHA256_DIGEST_LENGTH);
    const auto checksum = Hash(payload);
    if (std::memcmp(checksum.data(), bytes.data() + payload.size(), checksum.size()) != 0)
        return Status::Corruption("namespace intent checksum mismatch");
    bytes = payload.substr(kNamespaceMagic.size());
    NamespaceIntent intent;
    intent.operation = static_cast<NamespaceOperation>(static_cast<unsigned char>(bytes.front()));
    bytes.remove_prefix(1);
    intent.target_id = Get32(bytes); intent.ttl = Get64(bytes);
    const uint64_t name_size = Get32(bytes), key_size = Get32(bytes), value_size = Get32(bytes);
    if (name_size + key_size + value_size != bytes.size() || name_size > config.max_request_bytes ||
        key_size != 8 + 64 || value_size > kRecordFixedBytes + uint64_t{config.max_request_bytes} || !intent.target_id)
        return Status::Corruption("invalid namespace intent fields");
    intent.name.assign(bytes.substr(0, name_size)); bytes.remove_prefix(name_size);
    intent.receipt_key.assign(bytes.substr(0, key_size)); bytes.remove_prefix(key_size);
    intent.receipt_value.assign(bytes);
    if (!NamespaceArguments(intent.operation, intent.name,
            intent.operation == NamespaceOperation::Drop ? intent.target_id : 0, intent.ttl).ok() ||
        intent.receipt_key.compare(0, 8, "session/") != 0 || !Hex(std::string_view(intent.receipt_key).substr(8), 64))
        return Status::Corruption("invalid namespace intent identity");
    *output = std::move(intent);
    return {};
}

} // namespace

struct SessionStore::Impl {
    struct Entry {
        std::mutex mutex;
        std::string principal;
        uint64_t created = 0, expires = 0;
        bool retiring = false;
        bool namespace_pending = false; // Protected by this entry's mutex.
        uint64_t uncertain_number = 0;
        std::multimap<uint64_t, std::string>::iterator expiry;
    };
    DB& db;
    const SessionConfig config;
    Clock clock;
    TestHook hook;
    std::unique_ptr<ColumnFamilyHandle> family;
    std::string owner;
    std::atomic<bool> stopping{false};
    std::mutex namespace_mutex;
    bool namespace_blocked = false; // Protected by namespace_mutex.
    std::atomic<bool> namespace_recovery_required{false};
    mutable std::mutex mutex;
    std::map<std::string, std::shared_ptr<Entry>, std::less<>> entries;
    std::map<std::string, size_t, std::less<>> principal_counts;
    std::multimap<uint64_t, std::string> expiry;

    Impl(DB& database, SessionConfig limits, Clock time, TestHook test)
        : db(database), config(limits), clock(time ? std::move(time) : Clock(Now)), hook(std::move(test)) {}

    void Point(std::string_view name) { if (hook) hook(name); }
    Status Ready() const { return stopping.load(std::memory_order_acquire) ? Stopping() : Status{}; }
    bool Principal(std::string_view principal) const {
        return !principal.empty() && principal.size() <= config.max_request_bytes &&
            principal.find('\0') == std::string_view::npos;
    }
    void Remove(std::string_view id, const std::shared_ptr<Entry>& entry) {
        std::lock_guard<std::mutex> lock(mutex);
        const auto found = entries.find(id);
        if (found == entries.end() || found->second != entry) return;
        expiry.erase(entry->expiry);
        const auto principal = principal_counts.find(entry->principal);
        if (principal != principal_counts.end() && --principal->second == 0) principal_counts.erase(principal);
        entries.erase(found);
    }
    Status Add(std::string id, const Record& record, std::shared_ptr<Entry>* output) {
        auto entry = std::make_shared<Entry>();
        entry->principal = record.principal; entry->created = record.created; entry->expires = record.expires;
        std::lock_guard<std::mutex> lock(mutex);
        if (entries.size() >= config.max_sessions) return Status::Busy("session capacity is exhausted");
        const auto principal = principal_counts.find(record.principal);
        if (principal != principal_counts.end() && principal->second >= config.max_sessions_per_principal)
            return Status::Busy("principal session capacity is exhausted");
        if (entries.find(id) != entries.end()) return Status::Corruption("duplicate server session identity");
        // Roll back every partial index insertion if allocation fails.
        auto count = principal_counts.try_emplace(record.principal, 0).first;
        try {
            entry->expiry = expiry.emplace(record.expires, id);
            try { entries.emplace(std::move(id), entry); }
            catch (...) { expiry.erase(entry->expiry); throw; }
        } catch (...) {
            if (!count->second) principal_counts.erase(count);
            throw;
        }
        ++count->second;
        *output = std::move(entry);
        return {};
    }
    std::shared_ptr<Entry> Find(std::string_view principal, std::string_view id) {
        if (!Principal(principal) || !Hex(id, 64)) return {};
        std::lock_guard<std::mutex> lock(mutex);
        const auto found = entries.find(id);
        if (found == entries.end() || found->second->principal != principal) return {};
        return found->second;
    }
    Status Delete(std::string_view id, const std::shared_ptr<Entry>& entry) {
        if (entry->namespace_pending)
            return Status::Incomplete("pending namespace command requires reopen before session removal");
        entry->retiring = true;
        WriteOptions writes; writes.sync = true;
        const auto status = db.Delete(writes, *family, Key(id));
        if (status.ok()) Remove(id, entry);
        return status;
    }
    Status Prune() {
        for (;;) {
            auto ready = Ready(); if (!ready.ok()) return ready;
            const auto now = clock();
            std::string id;
            std::shared_ptr<Entry> entry;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (expiry.empty() || expiry.begin()->first > now) return {};
                id = expiry.begin()->second;
                entry = entries.at(id);
            }
            std::unique_lock<std::mutex> lock(entry->mutex, std::try_to_lock);
            // An executing request keeps its slot until it leaves. No global
            // lock spans I/O and a busy expired session cannot be evicted.
            if (!lock.owns_lock()) return {};
            if (entry->expires > clock()) return {};
            const auto status = Delete(id, entry);
            if (!status.ok()) return status;
        }
    }
    Status LoadRecord(std::string_view id, const Entry& entry, Record* record) {
        std::vector<uint8_t> bytes;
        auto status = db.Get({}, *family, Key(id), &bytes);
        if (status.IsNotFound()) return Status::Incomplete("registered session record is missing; reopen required");
        if (!status.ok()) return status;
        status = Decode(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), config, record);
        if (!status.ok()) return status;
        if (record->principal != entry.principal || record->created != entry.created || record->expires != entry.expires)
            return Status::Corruption("session descriptor changed unexpectedly");
        return {};
    }
    Status CompleteNamespace(const NamespaceIntent& intent) {
        Record receipt, previous;
        auto status = Decode(intent.receipt_value, config, &receipt);
        if (!status.ok()) return status;
        if (!receipt.number || !receipt.sync)
            return Status::Corruption("namespace receipt lacks a synchronous request number");
        const auto canonical = NamespaceCanonical(intent.operation, intent.name,
            intent.operation == NamespaceOperation::Drop ? intent.target_id : 0, intent.ttl);
        if (canonical.size() > config.max_request_bytes)
            return Status::Corruption("namespace intent exceeds canonical request limit");
        std::string fingerprint("axiom-session-write-v1\0", 23);
        fingerprint.push_back('\1'); fingerprint += canonical;
        if (receipt.digest != Hash(fingerprint))
            return Status::Corruption("namespace intent and receipt differ");
        std::vector<uint8_t> bytes;
        status = db.Get({}, *family, intent.receipt_key, &bytes);
        if (status.IsNotFound()) return Status::Corruption("namespace intent lost its session");
        if (!status.ok()) return status;
        status = Decode(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), config, &previous);
        if (!status.ok()) return status;
        if (previous.principal != receipt.principal || previous.created != receipt.created ||
            previous.expires != receipt.expires || previous.number == UINT64_MAX ||
            previous.number + 1 != receipt.number)
            return Status::Corruption("namespace intent is not the next session request");
        // Settle a recovered visible intent before publishing catalog changes.
        // Its receipt is never installed separately from removing this intent.
        status = db.SyncWAL();
        if (!status.ok()) return status;
        Point("namespace_intent_durable");
        if (intent.operation == NamespaceOperation::Create) {
            ColumnFamilyOptions options; options.ttl_seconds = intent.ttl;
            std::unique_ptr<ColumnFamilyHandle> created;
            status = db.EnsureColumnFamily(intent.name, options, intent.target_id, &created);
        } else {
            status = db.EnsureColumnFamilyDropped(intent.name, intent.target_id);
        }
        if (!status.ok()) return status;
        Point("namespace_catalog_durable");
        WriteBatch complete;
        status = complete.Put(*family, intent.receipt_key, intent.receipt_value);
        if (status.ok()) status = complete.Delete(*family, kNamespacePendingKey);
        if (!status.ok()) return status;
        WriteOptions writes; writes.sync = true;
        return db.Write(writes, complete);
    }
    Status RecoverNamespace() {
        std::vector<uint8_t> bytes;
        auto status = db.Get({}, *family, kNamespacePendingKey, &bytes);
        if (status.IsNotFound()) return {};
        if (!status.ok()) return status;
        NamespaceIntent intent;
        status = DecodeIntent(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), config, &intent);
        return status.ok() ? CompleteNamespace(intent) : status;
    }
    Status Bootstrap(const std::string& directory) {
        // Refuse WAL-disabled or failed databases before creating any metadata.
        auto status = db.SyncWAL();
        if (!status.ok()) return status;
        File parent(::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (parent.fd < 0) return Io();
        std::string identity, sidecar;
        bool found = false;
        status = ReadExactFile(parent.fd, "IDENTITY", 33, &identity, &found);
        if (!status.ok()) return status;
        if (!found || identity.back() != '\n' || !Hex(std::string_view(identity).substr(0, 32), 32))
            return Status::Corruption("invalid database IDENTITY for server sessions");
        identity.pop_back();
        status = ReadExactFile(parent.fd, kIdentityFile, kSidecarBytes, &sidecar, &found);
        if (!status.ok()) return status;
        auto family_status = db.GetColumnFamily(kSessionCF, &family);
        if (!family_status.ok() && !family_status.IsNotFound()) return family_status;
        if (found) {
            status = ParseSidecar(sidecar, identity, &owner);
            if (!status.ok()) return status;
            // A previous bootstrap may have stopped after publishing the name
            // but before its directory barrier. Settle it before CF creation.
            File sidecar_file(::openat(parent.fd, kIdentityFile, O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
            if (sidecar_file.fd < 0 || ::fsync(sidecar_file.fd) != 0 || ::fsync(parent.fd) != 0) return Io();
        } else {
            if (family_status.ok()) return Status::InvalidArgument("reserved session family exists without server ownership metadata");
            owner = RandomId();
            status = WriteSidecar(parent.fd, Sidecar(identity, owner));
            if (!status.ok()) return status;
        }
        Point("bootstrap_intent_durable");
        if (family_status.IsNotFound()) {
            status = db.CreateColumnFamily(kSessionCF, {}, &family);
            if (!status.ok()) return status;
        }
        Point("bootstrap_family_created");
        const std::string marker = std::string(kSidecarMagic) + owner;
        std::vector<uint8_t> existing;
        status = db.Get({}, *family, kMarkerKey, &existing);
        if (status.IsNotFound()) {
            auto iterator = db.NewIterator({}, *family);
            if (!iterator) return Status::IOError("session bootstrap returned no iterator");
            iterator->SeekToFirst();
            if (!iterator->status().ok()) return iterator->status();
            if (iterator->Valid()) return Status::Corruption("unmarked session family is not empty");
            WriteOptions writes; writes.sync = true;
            status = db.Put(writes, *family, kMarkerKey, marker);
        } else if (status.ok() && std::string(existing.begin(), existing.end()) != marker) {
            return Status::Corruption("session family ownership marker mismatch");
        }
        if (!status.ok()) return status;
        // Also settle an existing visible marker after an earlier uncertain
        // bootstrap response; visibility alone never establishes durability.
        status = db.SyncWAL();
        if (!status.ok()) return status;
        Point("bootstrap_marker_durable");
        // No listener or session expiry cleanup can run before this recovery.
        // An expired session can still own a durable, accepted catalog intent.
        status = RecoverNamespace();
        if (!status.ok()) return status;
        auto iterator = db.NewIterator({}, *family);
        if (!iterator) return Status::IOError("session loading returned no iterator");
        for (iterator->SeekToFirst(); iterator->Valid(); iterator->Next()) {
            const auto key = iterator->key().ToString();
            if (key == kMarkerKey) continue;
            if (key.compare(0, 8, "session/") != 0 || !Hex(std::string_view(key).substr(8), 64))
                return Status::Corruption("unknown private session metadata key");
            Record record;
            status = Decode(iterator->value().view(), config, &record);
            if (!status.ok()) return status;
            if (record.expires <= clock()) {
                WriteOptions writes; writes.sync = true;
                status = db.Delete(writes, *family, key);
                if (!status.ok()) return status;
                continue;
            }
            if (record.expires - record.created > config.max_lifetime_ms)
                return Status::InvalidArgument("persisted session lifetime exceeds configured maximum");
            std::shared_ptr<Entry> entry;
            status = Add(key.substr(8), record, &entry);
            if (!status.ok()) return status;
        }
        return iterator->status();
    }
};

SessionStore::SessionStore(std::unique_ptr<Impl> implementation) : impl_(std::move(implementation)) {}
SessionStore::~SessionStore() = default;
bool SessionStore::IsInternalNamespace(std::string_view name) noexcept {
    return name.substr(0, std::string_view("__axiom_server_").size()) == "__axiom_server_";
}
Status SessionStore::Open(DB& database, const std::string& directory, SessionConfig config,
                          std::unique_ptr<SessionStore>* output, Clock clock) {
    return OpenImpl(database, directory, config, output, std::move(clock), {});
}
Status SessionStore::OpenImpl(DB& database, const std::string& directory, SessionConfig config,
                              std::unique_ptr<SessionStore>* output, Clock clock, TestHook hook) {
    if (!output) return Status::InvalidArgument("null session store output");
    output->reset();
    return Guard([&]() -> Status {
        if (!config.max_sessions || !config.max_sessions_per_principal ||
            config.max_sessions_per_principal > config.max_sessions || !config.max_lifetime_ms ||
            !config.max_request_bytes || config.max_request_bytes > UINT32_MAX ||
            directory.empty() || directory.find('\0') != std::string::npos)
            return Status::InvalidArgument("invalid explicit session configuration");
        auto implementation = std::make_unique<Impl>(database, config, std::move(clock), std::move(hook));
        auto status = implementation->Bootstrap(directory);
        if (!status.ok()) return status;
        output->reset(new SessionStore(std::move(implementation)));
        return {};
    });
}
void SessionStore::Stop() noexcept { impl_->stopping.store(true, std::memory_order_release); }
size_t SessionStore::Size() const { std::lock_guard<std::mutex> lock(impl_->mutex); return impl_->entries.size(); }
bool SessionStore::RequiresRecovery() const noexcept {
    return impl_->namespace_recovery_required.load(std::memory_order_acquire);
}

Status SessionStore::Create(std::string_view principal, uint64_t lifetime_ms, SessionInfo* output) {
    if (!output) return Status::InvalidArgument("null session output");
    return Guard([&]() -> Status {
        auto status = impl_->Ready(); if (!status.ok()) return status;
        if (!impl_->Principal(principal) || !lifetime_ms || lifetime_ms > impl_->config.max_lifetime_ms)
            return Status::InvalidArgument("invalid session principal or lifetime");
        const auto now = impl_->clock();
        if (!now || now > UINT64_MAX - lifetime_ms) return Status::InvalidArgument("session expiration overflows clock");
        status = impl_->Prune(); if (!status.ok()) return status;
        Record record{std::string(principal), now, now + lifetime_ms, 0, false, {}};
        const std::string id = RandomId();
        const std::string encoded = Encode(record);
        // Prepare response before publishing, so success requires no allocation.
        SessionInfo info{id, now, now + lifetime_ms, 0};
        std::shared_ptr<Impl::Entry> entry;
        status = impl_->Add(id, record, &entry);
        if (!status.ok()) return status;
        impl_->Point("session_create_indexed");
        std::unique_lock<std::mutex> lock(entry->mutex);
        status = impl_->Ready();
        // Expiry cleanup can retire a newly indexed descriptor before this
        // caller acquires its mutex. Never resurrect its deleted record and
        // return an identifier which is no longer present in the live index.
        if (status.ok() && (entry->retiring || entry->expires <= impl_->clock()))
            status = Status::TimedOut("session expired during creation");
        if (status.ok()) {
            WriteOptions writes; writes.sync = true;
            status = impl_->db.Put(writes, *impl_->family, Key(id), encoded);
        }
        if (!status.ok()) {
            // Indeterminate creations retain their bounded slot until expiry;
            // their identifier was never returned and is not guessed/reused.
            if (!Uncertain(status)) impl_->Remove(id, entry);
            return status;
        }
        *output = std::move(info);
        return {};
    });
}
Status SessionStore::Close(std::string_view principal, std::string_view id) {
    return Guard([&]() -> Status {
        auto status = impl_->Ready(); if (!status.ok()) return status;
        auto entry = impl_->Find(principal, id);
        if (!entry) return Unknown();
        std::unique_lock<std::mutex> lock(entry->mutex, std::try_to_lock);
        if (!lock.owns_lock()) return Status::Busy("session has an active request");
        // Repeating a failed Close repeats only this metadata deletion, never
        // the user's mutation. Durable success releases the bounded slot.
        return impl_->Delete(id, entry);
    });
}
Status SessionStore::Validate(std::string_view principal, std::string_view id, SessionInfo* output) {
    if (!output) return Status::InvalidArgument("null session descriptor output");
    return Guard([&]() -> Status {
        auto status = impl_->Ready(); if (!status.ok()) return status;
        auto entry = impl_->Find(principal, id);
        if (!entry) return Unknown();
        std::unique_lock<std::mutex> lock(entry->mutex, std::try_to_lock);
        if (!lock.owns_lock()) return Status::Busy("session has an active request");
        if (entry->retiring || entry->expires <= impl_->clock()) return Unknown();
        Record record;
        status = impl_->LoadRecord(id, *entry, &record);
        if (!status.ok()) return status;
        SessionInfo info{std::string(id), record.created, record.expires, record.number};
        *output = std::move(info);
        return {};
    });
}
Status SessionStore::Execute(std::string_view principal, std::string_view id, uint64_t number,
                             std::string_view canonical, const WriteOptions& options,
                             const MutationBuilder& build, SessionResult* output) {
    if (!output) return Status::InvalidArgument("null session result");
    *output = {};
    const auto result = Guard([&]() -> Status {
        if (!build) return Status::InvalidArgument("missing retry mutation builder");
        return ExecuteTransaction(principal, id, number, canonical, options,
            [&](const ColumnFamilyHandle& private_family, Slice receipt_key, Slice receipt_value) -> Status {
                WriteBatch batch;
                auto status = build(&batch);
                if (!status.ok()) return status;
                if (!batch.Count()) return Status::InvalidArgument("retryable write must contain a mutation");
                struct Check : WriteBatch::Handler {
                    uint32_t private_family;
                    explicit Check(uint32_t id_value) : private_family(id_value) {}
                    Status Record(WriteBatch::Type, uint32_t family_id, Slice, Slice) override {
                        return family_id == private_family ? Status::InvalidArgument("user mutation targets session metadata") : Status{};
                    }
                } check(private_family.id());
                status = batch.Iterate(check); if (!status.ok()) return status;
                status = batch.Put(private_family, receipt_key, receipt_value);
                if (!status.ok()) return status;
                return impl_->db.Write(options, batch);
            }, output);
    });
    if (Uncertain(result)) output->outcome_uncertain = true;
    return result;
}
Status SessionStore::ExecuteTransaction(std::string_view principal, std::string_view id, uint64_t number,
                                        std::string_view canonical, const WriteOptions& options,
                                        const CommitBuilder& commit, SessionResult* output) {
    if (!output) return Status::InvalidArgument("null session result");
    *output = {};
    std::shared_ptr<Impl::Entry> entry;
    const auto result = Guard([&]() -> Status {
        auto status = impl_->Ready(); if (!status.ok()) return status;
        if (!number || canonical.empty() || canonical.size() > impl_->config.max_request_bytes || !commit)
            return Status::InvalidArgument("invalid retry number or canonical request");
        entry = impl_->Find(principal, id);
        if (!entry) return Unknown();
        std::unique_lock<std::mutex> lock(entry->mutex, std::try_to_lock);
        if (!lock.owns_lock()) return Status::Busy("session has an active request");
        if (entry->retiring || entry->expires <= impl_->clock()) return Unknown();
        status = impl_->Ready(); if (!status.ok()) return status;
        Record record;
        impl_->Point("before_session_receipt_read");
        if (entry->namespace_pending) {
            output->outcome_uncertain = true;
            return Status::Incomplete("namespace command recovery requires reopen");
        }
        status = impl_->LoadRecord(id, *entry, &record);
        if (!status.ok()) { output->outcome_uncertain = true; return status; }
        // Hash an explicit domain and durability byte with the caller's
        // unambiguous canonical message; no native family IDs are retained.
        std::string fingerprint("axiom-session-write-v1\0", 23);
        fingerprint += options.sync ? '\1' : '\0'; fingerprint.append(canonical);
        const auto digest = Hash(fingerprint);
        if (entry->uncertain_number) {
            output->outcome_uncertain = true;
            if (record.number != entry->uncertain_number)
                return Status::Incomplete("uncertain session write has no visible receipt; reopen required");
            status = impl_->db.SyncWAL();
            if (!status.ok()) return status;
            entry->uncertain_number = 0;
            output->outcome_uncertain = false;
        }
        if (number == record.number) {
            if (record.digest != digest || record.sync != options.sync)
                return Status::InvalidArgument("retry request number was reused with different content or durability");
            output->replayed = true;
            if (record.sync) {
                status = impl_->db.SyncWAL();
                if (!status.ok()) { output->outcome_uncertain = true; return status; }
            }
            return {};
        }
        if (record.number == UINT64_MAX || number != record.number + 1)
            return Status::InvalidArgument("request number is stale or out of order");
        if (entry->expires <= impl_->clock()) return Unknown();
        status = impl_->Ready(); if (!status.ok()) return status;
        record.number = number; record.sync = options.sync; record.digest = digest;
        const std::string receipt_key = Key(id), receipt_value = Encode(record);
        impl_->Point("before_session_write");
        // Mark before entering the native commit, so an exception cannot leave
        // this session free to reapply an outcome that has not been resolved.
        entry->uncertain_number = number;
        status = commit(*impl_->family, receipt_key, receipt_value);
        if (status.ok() || !Uncertain(status)) entry->uncertain_number = 0;
        output->outcome_uncertain = Uncertain(status);
        impl_->Point("after_session_write");
        return status;
    });
    // Receipt reads and fingerprint construction can throw before a new
    // commit is submitted. The caller may be retrying an earlier successful
    // commit, so these failures must preserve uncertainty too.
    if (Uncertain(result)) output->outcome_uncertain = true;
    return result;
}

Status SessionStore::ExecuteNamespace(std::string_view principal, std::string_view id, uint64_t number,
                                      NamespaceOperation operation, std::string_view name,
                                      uint32_t drop_id, uint64_t ttl, SessionResult* output) {
    if (!output) return Status::InvalidArgument("null namespace result");
    *output = {};
    const auto result = Guard([&]() -> Status {
        auto status = NamespaceArguments(operation, name, drop_id, ttl);
        if (!status.ok()) return status;
        if (name.size() > impl_->config.max_request_bytes)
            return Status::InvalidArgument("namespace name exceeds request limit");
        const auto canonical = NamespaceCanonical(operation, name, drop_id, ttl);
        // Session identities are never reused. If this entry is removed before
        // ExecuteTransaction acquires it, that call refuses the request and
        // never invokes this callback. The callback holds this entry's mutex.
        const auto entry = impl_->Find(principal, id);
        if (!entry) return Unknown();
        WriteOptions writes; writes.sync = true;
        return ExecuteTransaction(principal, id, number, canonical, writes,
            [&](const ColumnFamilyHandle& metadata, Slice receipt_key, Slice receipt_value) -> Status {
                std::unique_lock<std::mutex> command(impl_->namespace_mutex, std::try_to_lock);
                if (!command.owns_lock()) return Status::Busy("another namespace command is active");
                if (impl_->namespace_blocked) return Status::Incomplete("namespace command recovery requires reopen");
                auto ready = impl_->Ready(); if (!ready.ok()) return ready;
                std::unique_ptr<ColumnFamilyHandle> existing;
                auto status = impl_->db.GetColumnFamily(name, &existing);
                uint64_t target = drop_id;
                if (operation == NamespaceOperation::Create) {
                    if (status.ok()) return Status::InvalidArgument("namespace already exists");
                    if (!status.IsNotFound()) return status;
                    if (!impl_->db.GetIntProperty("axiom.next-column-family-id", &target))
                        return Status::Incomplete("cannot read next namespace identity");
                    if (!target || target > UINT32_MAX)
                        return Status::InvalidArgument("namespace identities exhausted");
                } else {
                    if (!status.ok()) return status;
                    if (existing->id() != drop_id) return Status::Aborted("namespace identity changed");
                }
                NamespaceIntent intent{operation, static_cast<uint32_t>(target), ttl,
                    std::string(name), receipt_key.ToString(), receipt_value.ToString()};
                const auto encoded = EncodeIntent(intent);
                impl_->Point("before_namespace_intent");
                entry->namespace_pending = true;
                impl_->namespace_blocked = true;
                struct PendingGuard {
                    Impl& owner;
                    ~PendingGuard() {
                        if (owner.namespace_blocked)
                            owner.namespace_recovery_required.store(true, std::memory_order_release);
                    }
                } pending{*impl_};
                status = impl_->db.Put(writes, metadata, kNamespacePendingKey, encoded);
                if (!status.ok()) {
                    if (!Uncertain(status)) {
                        entry->namespace_pending = false;
                        impl_->namespace_blocked = false;
                    }
                    return status;
                }
                status = impl_->CompleteNamespace(intent);
                if (!status.ok())
                    return Status::Incomplete("namespace command requires reopen: " + status.ToString());
                entry->namespace_pending = false;
                impl_->namespace_blocked = false;
                impl_->namespace_recovery_required.store(false, std::memory_order_release);
                impl_->Point("namespace_receipt_durable");
                return {};
            }, output);
    });
    if (Uncertain(result)) output->outcome_uncertain = true;
    return result;
}

} // namespace axiom::server
