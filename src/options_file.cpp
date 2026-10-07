#include "options_file.h"
#include "storage_io.h"
#include "column_family_registry.h"
#include <charconv>
#include <cstdio>
#include <fcntl.h>
#include <limits>
#include <cmath>
#include <nlohmann/json.hpp>
#define XXH_INLINE_ALL
#include <xxhash.h>

namespace axiom {
namespace {
using Json = nlohmann::json;
struct Fd { int value; ~Fd() { if (value >= 0) storage::close(value); } };
Status Io() { return Status::FromError({errno ? errno : EIO, std::system_category()}); }
Status Read(const std::string& path, std::string* text) {
    Fd file{storage::open(path.c_str(), O_RDONLY | O_CLOEXEC)};
    if (file.value < 0) return errno == ENOENT ? Status::NotFound(path) : Io();
    struct stat st{}; if (storage::fstat(file.value, &st) != 0) return Io();
    // Same metadata format bound as checkpoint/external manifests, independent
    // of any engine or benchmark workspace capacity.
    if (!S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > (64ll << 20))
        return Status::Corruption("invalid options file length");
    text->resize(static_cast<size_t>(st.st_size));
    for (size_t at = 0; at < text->size();) {
        const auto n = storage::read(file.value, text->data() + at, text->size() - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n ? Io() : Status::Corruption("truncated options file");
        at += static_cast<size_t>(n);
    }
    return {};
}
Status Write(const std::string& path, const std::string& text, bool exclusive) {
    Fd file{storage::open(path.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC | (exclusive ? O_EXCL : O_TRUNC), 0644)};
    if (file.value < 0) return Io();
    for (size_t at = 0; at < text.size();) {
        const auto n = storage::write(file.value, text.data() + at, text.size() - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return Io();
        at += static_cast<size_t>(n);
    }
    return storage::fsync(file.value) != 0 ? Io() : Status{};
}
Status Sync(const std::string& path) {
    Fd directory{storage::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    return directory.value < 0 || storage::fsync(directory.value) != 0 ? Io() : Status{};
}
std::string Digest(const std::string& bytes) {
    char hex[17]; std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(XXH3_64bits(bytes.data(), bytes.size())));
    return hex;
}
bool Version(const std::string& name, uint64_t* version) {
    if (name.compare(0, 8, "OPTIONS-") != 0) return false;
    const auto result = std::from_chars(name.data() + 8, name.data() + name.size(), *version);
    return result.ec == std::errc{} && result.ptr == name.data() + name.size() && *version &&
        name == "OPTIONS-" + std::to_string(*version);
}
Json Encode(const Options& options) {
    Json json{{"schema", 1u}, {"comparator", "axiom.bytewise"}, {"key_space", "axiom.column-family.v1"},
              {"record_format", 2u}};
#define OPTION(field) json[#field] = options.field
    OPTION(create_if_missing); OPTION(error_if_exists); OPTION(disable_wal);
    OPTION(memory_budget_bytes); OPTION(memtable_shards); OPTION(adaptive_memtable_shards); OPTION(memtable_bytes);
    OPTION(flush_threads); OPTION(compaction_threads); OPTION(merge_partitions); OPTION(k_l0); OPTION(k_general);
    OPTION(l0_generations); OPTION(routing_bits); OPTION(routing_lookahead_bits); OPTION(align_small_records);
    OPTION(routing_fill_target);
    OPTION(ttl_seconds);
#undef OPTION
    return json;
}
template<class Integer> bool Number(const Json& json, const char* key, Integer* result) {
    const auto& value = json.at(key);
    if (!value.is_number_unsigned() || value.get<uint64_t>() > std::numeric_limits<Integer>::max()) return false;
    *result = static_cast<Integer>(value.get<uint64_t>()); return true;
}
Status Decode(const Json& json, Options* options) {
    if (json.at("schema") != 1u) return Status::NotSupported("unsupported options schema");
    if (json.at("comparator") != "axiom.bytewise" || json.at("key_space") != "axiom.column-family.v1" || json.at("record_format") != 2u)
        return Status::NotSupported("unsupported persisted comparator, key space or record format");
    Options loaded = *options; // retain runtime objects supplied by the caller
#define NUMBER(field) if (!Number(json, #field, &loaded.field)) return Status::Corruption("invalid options field: " #field)
    NUMBER(memory_budget_bytes); NUMBER(memtable_shards); NUMBER(memtable_bytes); NUMBER(flush_threads);
    NUMBER(compaction_threads); NUMBER(merge_partitions); NUMBER(k_l0); NUMBER(k_general); NUMBER(l0_generations);
    NUMBER(routing_bits); NUMBER(routing_lookahead_bits);
#undef NUMBER
    loaded.routing_fill_target = json.value("routing_fill_target", 0.0);
    if (!std::isfinite(loaded.routing_fill_target) || loaded.routing_fill_target < 0 || loaded.routing_fill_target >= 1)
        return Status::Corruption("invalid persisted routing fill target");
#define BOOLEAN(field) if (!json.at(#field).is_boolean()) return Status::Corruption("invalid options field: " #field); else loaded.field = json.at(#field).get<bool>()
    BOOLEAN(create_if_missing); BOOLEAN(error_if_exists); BOOLEAN(disable_wal);
    BOOLEAN(adaptive_memtable_shards); BOOLEAN(align_small_records);
#undef BOOLEAN
    const auto& ttls = json.at("ttl_seconds");
    if (!ttls.is_object()) return Status::Corruption("invalid persisted TTL options");
    loaded.ttl_seconds.clear();
    for (auto it = ttls.begin(); it != ttls.end(); ++it) {
        uint64_t duration = 0;
        if (it.key().empty() || !Number(ttls, it.key().c_str(), &duration) || duration > UINT64_MAX / 1000000u)
            return Status::Corruption("invalid persisted TTL duration");
        loaded.ttl_seconds[it.key()] = duration;
    }
    *options = std::move(loaded); return {};
}
Status Load(const std::string& directory, Options* options, Json* payload = nullptr) {
    std::string filename; auto status = CurrentOptionsFile(directory, &filename); if (!status.ok()) return status;
    std::string text; status = Read(directory + "/" + filename, &text);
    if (status.IsNotFound()) return Status::Corruption("CURRENT_OPTIONS names a missing options file");
    if (!status.ok()) return status;
    const auto envelope = Json::parse(text);
    const auto& json = envelope.at("options");
    if (envelope.at("checksum") != Digest(json.dump())) return Status::Corruption("options checksum mismatch");
    status = Decode(json, options); if (status.ok() && payload) *payload = json;
    return status;
}
template<class Function> Status Guard(Function&& function) {
    try { return function(); }
    catch (const Json::exception& error) { return Status::Corruption(std::string("invalid options file: ") + error.what()); }
    catch (const std::bad_alloc&) { return Status::Busy("options allocation failed"); }
    catch (const std::system_error& error) { return Status::FromError(error.code()); }
}
}
Status CurrentOptionsFile(const std::string& directory, std::string* filename) {
    std::string text; auto status = Read(directory + "/CURRENT_OPTIONS", &text);
    if (!status.ok()) return status;
    if (text.empty() || text.back() != '\n') return Status::Corruption("invalid CURRENT_OPTIONS");
    text.pop_back(); uint64_t version = 0;
    if (!Version(text, &version)) return Status::Corruption("invalid CURRENT_OPTIONS filename");
    *filename = std::move(text); return {};
}
Status LoadOptions(const std::string& directory, Options* options) {
    if (!options || directory.empty() || directory.find('\0') != std::string::npos)
        return Status::InvalidArgument("invalid options path or output");
    return Guard([&]() -> Status {
        Options loaded = *options;
        auto status = Load(directory, &loaded); if (!status.ok()) return status;
        // Families can be created/dropped after open. The registry is the
        // authoritative TTL binding; historical open assertions are not.
        ColumnFamilyRegistry registry(directory);
        status = registry.Open(false, false); if (!status.ok()) return status;
        loaded.ttl_seconds.clear();
        for (const auto& entry : registry.entries)
            if (entry.state == ColumnFamilyRegistry::State::kLive && entry.ttl_seconds)
                loaded.ttl_seconds[entry.name] = entry.ttl_seconds;
        *options = std::move(loaded); return {};
    });
}
Status ValidatePersistedOptions(const std::string& directory, const Options& options) {
    return Guard([&]() -> Status {
        Options old; auto status = Load(directory, &old);
        if (status.IsNotFound()) {
            std::error_code error;
            if (!storage::fs::is_directory(directory, error))
                return error && error != std::errc::no_such_file_or_directory ? Status::FromError(error) : Status{};
            for (const auto& entry : storage::fs::directory_iterator(directory)) {
                uint64_t version = 0;
                if (Version(entry.path().filename().string(), &version))
                    return Status::Corruption("options files exist without CURRENT_OPTIONS");
            }
            return {}; // Pre-options databases adopt an options record after a successful open.
        }
        if (!status.ok()) return status;
#define COMPATIBLE(field) if (old.field != options.field) return Status::InvalidArgument("incompatible persisted option: " #field)
        COMPATIBLE(k_l0); COMPATIBLE(k_general); COMPATIBLE(l0_generations);
#undef COMPATIBLE
        return {};
    });
}
Status PersistOptions(const std::string& directory, const Options& options) {
    return Guard([&]() -> Status {
        const auto payload = Encode(options);
        Options old; Json previous;
        auto status = Load(directory, &old, &previous);
        if (status.ok() && previous == payload) return {};
        if (!status.ok() && !status.IsNotFound()) return status;
        uint64_t version = 0;
        for (const auto& entry : storage::fs::directory_iterator(directory)) {
            uint64_t found = 0;
            if (Version(entry.path().filename().string(), &found)) version = std::max(version, found);
        }
        if (version == UINT64_MAX) return Status::InvalidArgument("options versions exhausted");
        const auto filename = "OPTIONS-" + std::to_string(version + 1);
        const auto temporary = directory + "/OPTIONS.tmp";
        const Json envelope{{"options", payload}, {"checksum", Digest(payload.dump())}};
        status = Write(temporary, envelope.dump(2) + "\n", false); if (!status.ok()) return status;
        if (storage::rename(temporary.c_str(), (directory + "/" + filename).c_str()) != 0) return Io();
        status = Sync(directory); if (!status.ok()) return status;
        const auto pointer = directory + "/CURRENT_OPTIONS.tmp";
        status = Write(pointer, filename + "\n", false); if (!status.ok()) return status;
        if (storage::rename(pointer.c_str(), (directory + "/CURRENT_OPTIONS").c_str()) != 0) return Io();
        return Sync(directory);
    });
}
}
