#include "compat/rocksdb/c.h"
#include "axiom/db.h"
#include "axiom/logger.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fcntl.h>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <sys/file.h>
#include <unistd.h>
#include <utility>

namespace {
using Status = axiom::Status;
using Slice = axiom::Slice;
Status Invalid(const char* why) { return Status::InvalidArgument(why); }
Status Unsupported(const char* why) { return Status::NotSupported(why); }
Status::Code ErrorCode(const std::error_code& error) noexcept {
    if (error == std::errc::illegal_byte_sequence) return Status::Code::kCorruption;
    if (error == std::errc::invalid_argument || error == std::errc::value_too_large) return Status::Code::kInvalidArgument;
    if (error == std::errc::resource_unavailable_try_again || error == std::errc::device_or_resource_busy) return Status::Code::kBusy;
    if (error == std::errc::timed_out) return Status::Code::kTimedOut;
    if (error == std::errc::operation_not_supported) return Status::Code::kNotSupported;
    if (error == std::errc::operation_canceled) return Status::Code::kAborted;
    if (error == std::errc::operation_in_progress) return Status::Code::kIncomplete;
    return Status::Code::kIOError;
}
template<class F> Status Guard(F&& f) noexcept {
    try { return f(); }
    catch (const std::system_error& e) { return {ErrorCode(e.code())}; }
    catch (const std::invalid_argument&) { return {Status::Code::kInvalidArgument}; }
    catch (const std::length_error&) { return {Status::Code::kInvalidArgument}; }
    catch (...) { return {Status::Code::kIncomplete}; }
}
void Diagnostic(axiom::LogLevel level, std::string_view message) noexcept {
    try {
        // A per-call sink avoids process-global mutable logging state. Native
        // stderr logging contains SIGPIPE and never changes a DB outcome.
        std::shared_ptr<axiom::Logger> sink;
        if (axiom::CreateStderrLogger(level, &sink).ok()) (void)sink->Log(level, "rocksdb-compat", message);
    } catch (...) {}
}
void Warn(const char* option) noexcept {
    try { Diagnostic(axiom::LogLevel::Warn, std::string("[axiom-rocksdb-compat] ignored option ") + option + "; native configuration preserved"); }
    catch (...) {}
}
void Log(const Status& status) noexcept {
    if (!status.ok()) {
        try { Diagnostic(axiom::LogLevel::Error, "[axiom-rocksdb-compat] " + status.ToString()); }
        catch (...) {}
    }
}
void Error(char** output, const Status& s) noexcept {
    if (s.ok()) return; // RocksDB preserves a previous error on success.
    if (!output) { Log(s); return; }
    static constexpr const char* codes[] = {"OK", "NotFound", "Corruption", "IOError", "InvalidArgument", "Busy", "TimedOut", "Aborted", "Incomplete", "ShutdownInProgress", "NotSupported"};
    const auto code = static_cast<size_t>(s.code());
    const char* name = code < sizeof(codes) / sizeof(*codes) ? codes[code] : "Incomplete";
    const size_t length = std::strlen(name) + s.message().size() + 3;
    char* text = static_cast<char*>(std::malloc(length));
    if (!text) { Log(s); return; }
    std::snprintf(text, length, "%s: %s", name, s.message().c_str());
    std::free(*output); *output = text;
}
template<class T> void Destroy(T* value) noexcept { try { delete value; } catch (...) {} }
template<class T> T* New() noexcept { try { return new T; } catch (...) { return nullptr; } }
std::string Bytes(const char* data, size_t size) { return std::string(size ? data : "", size); }
bool Valid(const char* data, size_t size) noexcept { return data || !size; }
struct State {
    std::unique_ptr<axiom::DB> db;
    std::atomic<bool> closed{false};
    int directory_fd = -1;
    ~State() { if (db) Log(Guard([&] { return db->Close(); })); if (directory_fd >= 0) ::close(directory_fd); }
};
Status Ready(const std::shared_ptr<State>& state) {
    if (!state || !state->db) return Invalid("null database");
    return state->closed.load(std::memory_order_acquire) ? Status::ShutdownInProgress("database closed") : Status{};
}
Status DirectoryLock(const char* name, bool create, int* output) {
    if (!name || !*name) return Invalid("invalid database path");
    if (create) std::filesystem::create_directories(name);
    int fd = ::open(name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return Status::FromError({errno, std::generic_category()});
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        const int error = errno; ::close(fd);
        return error == EWOULDBLOCK ? Status::Busy("database directory is already open") : Status::FromError({error, std::generic_category()});
    }
    *output = fd; return {};
}
char* Copy(Slice value, bool terminate = false) {
    if (value.size() == std::numeric_limits<size_t>::max()) throw std::length_error("value too large");
    const size_t size = value.size() + (terminate ? 1 : 0);
    char* data = static_cast<char*>(std::malloc(size ? size : 1));
    if (!data) throw std::bad_alloc();
    if (value.size()) std::memcpy(data, value.data(), value.size());
    if (terminate) data[value.size()] = 0;
    return data; // A present empty value must remain distinguishable from NotFound.
}
}
struct rocksdb_t { std::shared_ptr<State> state; };
struct rocksdb_options_t { axiom::Options value; bool create_missing_families = false; rocksdb_options_t() { value.create_if_missing = false; } };
struct rocksdb_column_family_handle_t { std::shared_ptr<State> state; std::unique_ptr<axiom::ColumnFamilyHandle> value; };
struct rocksdb_snapshot_t { std::shared_ptr<State> state; axiom::Snapshot value; };
struct rocksdb_readoptions_t {
    std::shared_ptr<State> snapshot_state;
    axiom::Snapshot snapshot;
    std::optional<std::string> lower, upper;
    bool prefix = false, tailing = false, ignore_ranges = false;
    int read_tier = 0;
    Status error;
};
struct rocksdb_writeoptions_t { axiom::WriteOptions value; bool disable_wal = false, ignore_missing = false; };
struct rocksdb_flushoptions_t { bool wait = true; };
struct rocksdb_iterator_t {
    std::shared_ptr<State> state;
    std::unique_ptr<axiom::ColumnFamilyHandle> family;
    rocksdb_readoptions_t options;
    mutable std::unique_ptr<axiom::Iterator> value;
    mutable Status error;
};
struct rocksdb_pinnableslice_t { std::vector<uint8_t> bytes; };
struct rocksdb_checkpoint_t { std::shared_ptr<State> state; };
struct rocksdb_writebatch_t {
    axiom::WriteBatch value;
    Status error;
    std::string encoded;
    std::vector<axiom::WriteBatch> savepoints;
};
namespace {
std::shared_ptr<State> Owner(const rocksdb_t* db) { return db ? db->state : nullptr; }
Status Family(const std::shared_ptr<State>& state, const rocksdb_column_family_handle_t* family, const axiom::ColumnFamilyHandle** result) {
    auto s = Ready(state); if (!s.ok()) return s;
    if (family && family->state != state) return Invalid("column family belongs to another database");
    *result = family ? family->value.get() : &state->db->DefaultColumnFamily(); return {};
}
Status Reads(const std::shared_ptr<State>& state, const rocksdb_readoptions_t* options, axiom::ReadOptions* out) {
    if (!options) return {};
    if (!options->error.ok()) return options->error;
    if (options->tailing || options->ignore_ranges || options->read_tier) return Unsupported("tailing, ignored range deletions and restricted read tiers are unsupported");
    if (options->snapshot_state && options->snapshot_state != state) return Invalid("snapshot belongs to another database");
    out->snapshot = options->snapshot; out->prefix_same_as_start = options->prefix;
    if (options->lower) out->iterate_lower_bound = Slice(*options->lower);
    if (options->upper) out->iterate_upper_bound = Slice(*options->upper);
    return {};
}
Status Writes(const rocksdb_writeoptions_t* options, axiom::WriteOptions* out) {
    if (!options) return {};
    if (options->disable_wal || options->ignore_missing) return Unsupported("per-write disable WAL and ignored missing families are unsupported");
    *out = options->value; return {};
}
Status Get(rocksdb_t* db, const rocksdb_readoptions_t* reads, const rocksdb_column_family_handle_t* family,
           const char* key, size_t size, std::vector<uint8_t>* out) {
    if (!Valid(key, size)) return Invalid("invalid key bytes");
    auto state = Owner(db); const axiom::ColumnFamilyHandle* cf;
    auto status = Family(state, family, &cf); if (!status.ok()) return status;
    axiom::ReadOptions options; status = Reads(state, reads, &options);
    return status.ok() ? state->db->Get(options, *cf, Slice(key, size), out) : status;
}
Status Refresh(const rocksdb_iterator_t* iterator) {
    if (!iterator) return Invalid("null iterator");
    auto status = Ready(iterator->state); if (!status.ok()) return status;
    axiom::ReadOptions options; status = Reads(iterator->state, &iterator->options, &options);
    if (!status.ok()) return status;
    iterator->value = iterator->state->db->NewIterator(options, *iterator->family);
    return iterator->value ? iterator->value->status() : Status::Incomplete("no iterator returned");
}
template<class Function> void Position(rocksdb_iterator_t* iterator, Function&& function) noexcept {
    if (!iterator) return;
    iterator->error = Guard([&] {
        auto status = Ready(iterator->state); if (!status.ok()) return status;
        if (!iterator->value) return iterator->error.ok() ? Invalid("invalid iterator") : iterator->error;
        return function();
    });
}
}
extern "C" {
void rocksdb_free(void* ptr) { std::free(ptr); }
rocksdb_options_t* rocksdb_options_create(void) { return New<rocksdb_options_t>(); }
void rocksdb_options_destroy(rocksdb_options_t* options) { Destroy(options); }
rocksdb_options_t* rocksdb_options_create_copy(rocksdb_options_t* options) {
    if (!options) return nullptr;
    try { return new rocksdb_options_t(*options); } catch (...) { return nullptr; }
}
void rocksdb_options_set_create_if_missing(rocksdb_options_t* o, unsigned char v) { if (o) o->value.create_if_missing = v != 0; }
void rocksdb_options_set_error_if_exists(rocksdb_options_t* o, unsigned char v) { if (o) o->value.error_if_exists = v != 0; }
void rocksdb_options_set_create_missing_column_families(rocksdb_options_t* o, unsigned char v) { if (o) o->create_missing_families = v != 0; }
#define IGNORED_OPTION(name, type) void name(rocksdb_options_t*, type) { Warn(#name); }
IGNORED_OPTION(rocksdb_options_set_paranoid_checks, unsigned char)
IGNORED_OPTION(rocksdb_options_set_compression, int)
IGNORED_OPTION(rocksdb_options_set_write_buffer_size, size_t)
IGNORED_OPTION(rocksdb_options_set_max_open_files, int)
IGNORED_OPTION(rocksdb_options_increase_parallelism, int)
IGNORED_OPTION(rocksdb_options_optimize_level_style_compaction, uint64_t)
IGNORED_OPTION(rocksdb_options_set_max_background_jobs, int)
IGNORED_OPTION(rocksdb_options_set_max_write_buffer_number, int)
#undef IGNORED_OPTION
void axiom_rocksdb_options_load(rocksdb_options_t* options, const char* path, char** error) {
    Error(error, Guard([&] { return options && path ? axiom::LoadOptions(path, &options->value) : Invalid("null options or path"); }));
}
rocksdb_t* rocksdb_open(const rocksdb_options_t* options, const char* name, char** error) {
    rocksdb_t* out = nullptr;
    Error(error, Guard([&] {
        if (!options) return Invalid("null options");
        auto result = std::make_unique<rocksdb_t>(); result->state = std::make_shared<State>();
        auto status = DirectoryLock(name, options->value.create_if_missing, &result->state->directory_fd);
        if (status.ok()) status = axiom::DB::Open(options->value, name, &result->state->db);
        if (status.ok()) {
            std::vector<axiom::ColumnFamilyDescriptor> families;
            status = result->state->db->ListColumnFamilies(&families);
            if (status.ok() && (families.size() != 1 || families.front().id != 0))
                status = Invalid("all existing column families must be opened through rocksdb_open_column_families");
        }
        if (status.ok()) out = result.release();
        return status;
    })); return out;
}
rocksdb_t* rocksdb_open_for_read_only(const rocksdb_options_t*, const char*, unsigned char, char** error) {
    Error(error, Guard([&] { return Unsupported("read-only open is not implemented"); })); return nullptr;
}
rocksdb_t* rocksdb_open_as_secondary(const rocksdb_options_t*, const char*, const char*, char** error) {
    Error(error, Guard([&] { return Unsupported("secondary instances are not implemented"); })); return nullptr;
}
void rocksdb_close(rocksdb_t* db) {
    if (!db) return;
    if (db->state && !db->state->closed.exchange(true, std::memory_order_acq_rel)) {
        Log(Guard([&] { return db->state->db->Close(); }));
        if (db->state->directory_fd >= 0) { ::close(db->state->directory_fd); db->state->directory_fd = -1; }
    }
    Destroy(db);
}
void rocksdb_repair_db(const rocksdb_options_t*, const char*, char** error) { Error(error, Guard([&] { return Unsupported("automatic repair is not implemented; use Axiom verification/recovery tools"); })); }
rocksdb_column_family_handle_t* rocksdb_create_column_family(rocksdb_t* db, const rocksdb_options_t* options, const char* name, char** error) {
    rocksdb_column_family_handle_t* out = nullptr;
    Error(error, Guard([&] {
        auto state = Owner(db); auto status = Ready(state); if (!status.ok()) return status;
        if (!options || !name) return Invalid("null family options or name");
        if (!options->value.merge_operators.empty() || !options->value.compaction_filters.empty() || !options->value.ttl_seconds.empty())
            return Unsupported("family callbacks and TTL are not part of this compatibility subset");
        auto result = std::make_unique<rocksdb_column_family_handle_t>(); result->state = state;
        status = state->db->CreateColumnFamily(name, {}, &result->value);
        if (status.ok()) out = result.release();
        return status;
    })); return out;
}
rocksdb_column_family_handle_t* rocksdb_get_default_column_family_handle(rocksdb_t* db) {
    rocksdb_column_family_handle_t* out = nullptr;
    Log(Guard([&] {
        auto state = Owner(db); auto status = Ready(state); if (!status.ok()) return status;
        auto result = std::make_unique<rocksdb_column_family_handle_t>(); result->state = state;
        status = state->db->GetColumnFamily("default", &result->value);
        if (status.ok()) out = result.release();
        return status;
    })); return out;
}
void rocksdb_column_family_handle_destroy(rocksdb_column_family_handle_t* handle) { Destroy(handle); }
uint32_t rocksdb_column_family_handle_get_id(rocksdb_column_family_handle_t* handle) { return handle ? handle->value->id() : 0; }
char* rocksdb_column_family_handle_get_name(rocksdb_column_family_handle_t* handle, size_t* length) {
    if (length) *length = 0;
    char* result = nullptr;
    Log(Guard([&] { if (!handle || !length) return Invalid("null family or name length"); result = Copy(handle->value->name()); *length = handle->value->name().size(); return Status{}; })); return result;
}
void rocksdb_drop_column_family(rocksdb_t* db, rocksdb_column_family_handle_t* family, char** error) {
    Error(error, Guard([&] {
        if (!family) return Invalid("null column family");
        auto state = Owner(db); const axiom::ColumnFamilyHandle* native;
        auto status = Family(state, family, &native); return status.ok() ? state->db->DropColumnFamily(*native) : status;
    }));
}
rocksdb_t* rocksdb_open_column_families(const rocksdb_options_t* options, const char* name, int count,
    const char* const* names, const rocksdb_options_t* const* family_options,
    rocksdb_column_family_handle_t** handles, char** error) {
    if (count > 0 && handles) for (int i = 0; i < count; ++i) handles[i] = nullptr;
    rocksdb_t* out = nullptr;
    Error(error, Guard([&] {
        if (!options || count <= 0 || !names || !family_options || !handles) return Invalid("invalid column family open arguments");
        std::set<std::string> requested;
        for (int i = 0; i < count; ++i) {
            if (!names[i] || !family_options[i] || !requested.emplace(names[i]).second) return Invalid("null or duplicate family specification");
            if (!family_options[i]->value.merge_operators.empty() || !family_options[i]->value.compaction_filters.empty() || !family_options[i]->value.ttl_seconds.empty())
                return Unsupported("family callbacks and TTL are not part of this compatibility subset");
        }
        if (!requested.count("default")) return Invalid("default column family must be included");
        auto result = std::make_unique<rocksdb_t>(); result->state = std::make_shared<State>();
        auto status = DirectoryLock(name, options->value.create_if_missing, &result->state->directory_fd);
        if (status.ok()) status = axiom::DB::Open(options->value, name, &result->state->db);
        if (!status.ok()) return status;
        std::vector<axiom::ColumnFamilyDescriptor> existing; status = result->state->db->ListColumnFamilies(&existing);
        if (!status.ok()) return status;
        for (const auto& family : existing) if (!requested.count(family.name)) return Invalid("all existing column families must be opened");
        if (!options->create_missing_families) for (const auto& family : requested) {
            bool found = false; for (const auto& item : existing) if (item.name == family) found = true;
            if (!found) return Invalid("missing column family and create_missing_column_families is false");
        }
        std::vector<std::unique_ptr<rocksdb_column_family_handle_t>> families;
        families.reserve(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i) {
            auto family = std::make_unique<rocksdb_column_family_handle_t>(); family->state = result->state;
            status = result->state->db->GetColumnFamily(names[i], &family->value);
            if (status.IsNotFound() && options->create_missing_families) status = result->state->db->CreateColumnFamily(names[i], {}, &family->value);
            if (!status.ok()) return status;
            families.push_back(std::move(family));
        }
        for (int i = 0; i < count; ++i) handles[i] = families[static_cast<size_t>(i)].release();
        out = result.release(); return Status{};
    })); return out;
}
char** rocksdb_list_column_families(const rocksdb_options_t*, const char*, size_t* count, char** error) {
    if (count) *count = 0;
    Error(error, Guard([&] { return Unsupported("offline column-family listing requires a native read-only metadata API"); })); return nullptr;
}
void rocksdb_list_column_families_destroy(char** list, size_t count) {
    if (list) { for (size_t i = 0; i < count; ++i) std::free(list[i]); std::free(list); }
}
#define POINT_WRITE(name, method) \
void rocksdb_##name##_cf(rocksdb_t* db, const rocksdb_writeoptions_t* options, rocksdb_column_family_handle_t* family, \
    const char* key, size_t key_size, const char* value, size_t value_size, char** error) { \
    Error(error, Guard([&] { \
        if (!Valid(key, key_size) || !Valid(value, value_size)) return Invalid("invalid write bytes"); \
        auto state = Owner(db); const axiom::ColumnFamilyHandle* native; auto status = Family(state, family, &native); \
        axiom::WriteOptions writes; if (status.ok()) status = Writes(options, &writes); \
        return status.ok() ? state->db->method(writes, *native, Slice(key, key_size), Slice(value, value_size)) : status; \
    })); \
} \
void rocksdb_##name(rocksdb_t* db, const rocksdb_writeoptions_t* options, const char* key, size_t key_size, \
    const char* value, size_t value_size, char** error) { rocksdb_##name##_cf(db, options, nullptr, key, key_size, value, value_size, error); }
POINT_WRITE(put, Put)
POINT_WRITE(merge, Merge)
#undef POINT_WRITE
void rocksdb_delete_cf(rocksdb_t* db, const rocksdb_writeoptions_t* options, rocksdb_column_family_handle_t* family,
    const char* key, size_t size, char** error) {
    Error(error, Guard([&] {
        if (!Valid(key, size)) return Invalid("invalid key bytes");
        auto state = Owner(db); const axiom::ColumnFamilyHandle* native; auto status = Family(state, family, &native);
        axiom::WriteOptions writes; if (status.ok()) status = Writes(options, &writes);
        return status.ok() ? state->db->Delete(writes, *native, Slice(key, size)) : status;
    }));
}
void rocksdb_delete(rocksdb_t* db, const rocksdb_writeoptions_t* options, const char* key, size_t size, char** error) {
    rocksdb_delete_cf(db, options, nullptr, key, size, error);
}
void rocksdb_delete_range_cf(rocksdb_t* db, const rocksdb_writeoptions_t* options, rocksdb_column_family_handle_t* family,
    const char* begin, size_t begin_size, const char* end, size_t end_size, char** error) {
    Error(error, Guard([&] {
        if (!Valid(begin, begin_size) || !Valid(end, end_size)) return Invalid("invalid range bytes");
        auto state = Owner(db); const axiom::ColumnFamilyHandle* native; auto status = Family(state, family, &native);
        axiom::WriteOptions writes; if (status.ok()) status = Writes(options, &writes);
        return status.ok() ? state->db->DeleteRange(writes, *native, Slice(begin, begin_size), Slice(end, end_size)) : status;
    }));
}
char* rocksdb_get_cf(rocksdb_t* db, const rocksdb_readoptions_t* options, rocksdb_column_family_handle_t* family,
    const char* key, size_t size, size_t* length, char** error) {
    if (length) *length = 0;
    char* out = nullptr;
    Error(error, Guard([&] {
        if (!length) return Invalid("null value length output");
        std::vector<uint8_t> value; auto status = Get(db, options, family, key, size, &value);
        if (status.IsNotFound()) return Status{};
        if (status.ok()) { out = Copy({value.data(), value.size()}); *length = value.size(); }
        return status;
    })); return out;
}
char* rocksdb_get(rocksdb_t* db, const rocksdb_readoptions_t* options, const char* key, size_t size, size_t* length, char** error) {
    return rocksdb_get_cf(db, options, nullptr, key, size, length, error);
}
rocksdb_pinnableslice_t* rocksdb_get_pinned_cf(rocksdb_t* db, const rocksdb_readoptions_t* options,
    rocksdb_column_family_handle_t* family, const char* key, size_t size, char** error) {
    rocksdb_pinnableslice_t* out = nullptr;
    Error(error, Guard([&] {
        auto result = std::make_unique<rocksdb_pinnableslice_t>();
        auto status = Get(db, options, family, key, size, &result->bytes);
        if (status.IsNotFound()) return Status{};
        if (status.ok()) out = result.release();
        return status;
    })); return out;
}
rocksdb_pinnableslice_t* rocksdb_get_pinned(rocksdb_t* db, const rocksdb_readoptions_t* options, const char* key, size_t size, char** error) {
    return rocksdb_get_pinned_cf(db, options, nullptr, key, size, error);
}
void rocksdb_pinnableslice_destroy(rocksdb_pinnableslice_t* value) { Destroy(value); }
const char* rocksdb_pinnableslice_value(const rocksdb_pinnableslice_t* value, size_t* length) {
    if (length) *length = value ? value->bytes.size() : 0;
    return value ? (value->bytes.empty() ? "" : reinterpret_cast<const char*>(value->bytes.data())) : nullptr;
}
void rocksdb_multi_get_cf(rocksdb_t* db, const rocksdb_readoptions_t* options,
    const rocksdb_column_family_handle_t* const* families, size_t count, const char* const* keys,
    const size_t* lengths, char** values, size_t* value_sizes, char** errors) {
    if (!values || !value_sizes || !errors) { Log(Guard([&] { return Invalid("null MultiGet output arrays"); })); return; }
    // MultiGet arrays are pure outputs, unlike the single errptr convention.
    // Never inspect or free previous caller-provided pointer values here.
    for (size_t i = 0; i < count; ++i) { values[i] = nullptr; value_sizes[i] = 0; errors[i] = nullptr; }
    auto setup = Guard([&] {
        auto state = Owner(db); auto status = Ready(state); if (!status.ok()) return status;
        if (count && (!keys || !lengths)) return Invalid("null MultiGet keys");
        axiom::ReadOptions reads; status = Reads(state, options, &reads); if (!status.ok()) return status;
        std::vector<const axiom::ColumnFamilyHandle*> native(count);
        std::vector<Slice> slices(count); std::vector<Status> statuses(count), ownership(count);
        std::vector<std::vector<uint8_t>> results(count);
        for (size_t i = 0; i < count; ++i) {
            slices[i] = {keys[i], lengths[i]}; ownership[i] = Family(state, families ? families[i] : nullptr, &native[i]);
        }
        status = state->db->MultiGet(reads, native.data(), slices.data(), count, results.data(), statuses.data());
        if (!status.ok()) return status;
        for (size_t i = 0; i < count; ++i) {
            const auto item = Guard([&] {
                if (!ownership[i].ok()) return ownership[i];
                if (statuses[i].IsNotFound()) return Status{};
                if (!statuses[i].ok()) return statuses[i];
                values[i] = Copy({results[i].data(), results[i].size()}); value_sizes[i] = results[i].size(); return Status{};
            }); Error(&errors[i], item);
        }
        return Status{};
    });
    if (!setup.ok()) for (size_t i = 0; i < count; ++i) { std::free(values[i]); values[i] = nullptr; value_sizes[i] = 0; Error(&errors[i], setup); }
}
void rocksdb_multi_get(rocksdb_t* db, const rocksdb_readoptions_t* options, size_t count,
    const char* const* keys, const size_t* lengths, char** values, size_t* value_sizes, char** errors) {
    rocksdb_multi_get_cf(db, options, nullptr, count, keys, lengths, values, value_sizes, errors);
}
rocksdb_readoptions_t* rocksdb_readoptions_create(void) { return New<rocksdb_readoptions_t>(); }
void rocksdb_readoptions_destroy(rocksdb_readoptions_t* options) { Destroy(options); }
void rocksdb_readoptions_set_snapshot(rocksdb_readoptions_t* options, const rocksdb_snapshot_t* snapshot) {
    if (!options) return;
    options->snapshot = snapshot ? snapshot->value : axiom::Snapshot{}; options->snapshot_state = snapshot ? snapshot->state : nullptr;
}
void rocksdb_readoptions_set_iterate_lower_bound(rocksdb_readoptions_t* options, const char* key, size_t size) {
    if (!options) return;
    options->error = Guard([&] { if (!Valid(key, size)) return Invalid("invalid lower bound"); options->lower = key ? std::optional<std::string>(Bytes(key, size)) : std::nullopt; return Status{}; });
}
void rocksdb_readoptions_set_iterate_upper_bound(rocksdb_readoptions_t* options, const char* key, size_t size) {
    if (!options) return;
    options->error = Guard([&] { if (!Valid(key, size)) return Invalid("invalid upper bound"); options->upper = key ? std::optional<std::string>(Bytes(key, size)) : std::nullopt; return Status{}; });
}
void rocksdb_readoptions_set_prefix_same_as_start(rocksdb_readoptions_t* options, unsigned char value) { if (options) options->prefix = value != 0; }
void rocksdb_readoptions_set_verify_checksums(rocksdb_readoptions_t*, unsigned char) { Warn("readoptions.verify_checksums (native checks remain enabled)"); }
void rocksdb_readoptions_set_fill_cache(rocksdb_readoptions_t*, unsigned char) { Warn("readoptions.fill_cache"); }
void rocksdb_readoptions_set_total_order_seek(rocksdb_readoptions_t*, unsigned char) { Warn("readoptions.total_order_seek (bytewise seek is always available)"); }
void rocksdb_readoptions_set_tailing(rocksdb_readoptions_t* options, unsigned char value) { if (options) options->tailing = value != 0; }
void rocksdb_readoptions_set_read_tier(rocksdb_readoptions_t* options, int value) { if (options) options->read_tier = value; }
void rocksdb_readoptions_set_ignore_range_deletions(rocksdb_readoptions_t* options, unsigned char value) { if (options) options->ignore_ranges = value != 0; }
rocksdb_writeoptions_t* rocksdb_writeoptions_create(void) { return New<rocksdb_writeoptions_t>(); }
void rocksdb_writeoptions_destroy(rocksdb_writeoptions_t* options) { Destroy(options); }
void rocksdb_writeoptions_set_sync(rocksdb_writeoptions_t* options, unsigned char value) { if (options) options->value.sync = value != 0; }
unsigned char rocksdb_writeoptions_get_sync(rocksdb_writeoptions_t* options) { return options && options->value.sync; }
void rocksdb_writeoptions_disable_WAL(rocksdb_writeoptions_t* options, int value) { if (options) options->disable_wal = value != 0; }
unsigned char rocksdb_writeoptions_get_disable_WAL(rocksdb_writeoptions_t* options) { return options && options->disable_wal; }
void rocksdb_writeoptions_set_no_slowdown(rocksdb_writeoptions_t* options, unsigned char value) { if (options) options->value.no_slowdown = value != 0; }
unsigned char rocksdb_writeoptions_get_no_slowdown(rocksdb_writeoptions_t* options) { return options && options->value.no_slowdown; }
void rocksdb_writeoptions_set_ignore_missing_column_families(rocksdb_writeoptions_t* options, unsigned char value) { if (options) options->ignore_missing = value != 0; }
rocksdb_flushoptions_t* rocksdb_flushoptions_create(void) { return New<rocksdb_flushoptions_t>(); }
void rocksdb_flushoptions_destroy(rocksdb_flushoptions_t* options) { Destroy(options); }
void rocksdb_flushoptions_set_wait(rocksdb_flushoptions_t* options, unsigned char value) { if (options) options->wait = value != 0; }
const rocksdb_snapshot_t* rocksdb_create_snapshot(rocksdb_t* db) {
    rocksdb_snapshot_t* out = nullptr;
    Log(Guard([&] {
        auto state = Owner(db); auto status = Ready(state); if (!status.ok()) return status;
        auto result = std::make_unique<rocksdb_snapshot_t>(); result->state = state; result->value = state->db->GetSnapshot();
        out = result.release(); return Status{};
    })); return out;
}
void rocksdb_release_snapshot(rocksdb_t* db, const rocksdb_snapshot_t* snapshot) {
    if (snapshot && Owner(db) != snapshot->state) { Diagnostic(axiom::LogLevel::Error, "[axiom-rocksdb-compat] snapshot belongs to another database"); return; }
    Destroy(snapshot);
}
uint64_t rocksdb_snapshot_get_sequence_number(const rocksdb_snapshot_t* snapshot) {
    if (!snapshot) return 0;
    const auto before = snapshot->value.read_before(); return before ? before - 1 : 0;
}
rocksdb_iterator_t* rocksdb_create_iterator_cf(rocksdb_t* db, const rocksdb_readoptions_t* options, rocksdb_column_family_handle_t* family) {
    auto out = New<rocksdb_iterator_t>(); if (!out) return nullptr;
    out->error = Guard([&] {
        out->state = Owner(db); const axiom::ColumnFamilyHandle* native;
        auto status = Family(out->state, family, &native); if (!status.ok()) return status;
        out->family = std::make_unique<axiom::ColumnFamilyHandle>(*native);
        if (options) out->options = *options;
        return Refresh(out);
    }); return out;
}
rocksdb_iterator_t* rocksdb_create_iterator(rocksdb_t* db, const rocksdb_readoptions_t* options) { return rocksdb_create_iterator_cf(db, options, nullptr); }
void rocksdb_create_iterators(rocksdb_t* db, rocksdb_readoptions_t* options, rocksdb_column_family_handle_t** families,
    rocksdb_iterator_t** iterators, size_t count, char** error) {
    if (iterators) for (size_t i = 0; i < count; ++i) iterators[i] = nullptr;
    Error(error, Guard([&] {
        if (count && (!families || !iterators)) return Invalid("null iterator arrays");
        auto state = Owner(db); auto status = Ready(state); if (!status.ok()) return status;
        rocksdb_readoptions_t reads = options ? *options : rocksdb_readoptions_t{};
        // RocksDB's multi-iterator creation captures a common view.
        if (!reads.snapshot) { reads.snapshot = state->db->GetSnapshot(); reads.snapshot_state = state; }
        std::vector<std::unique_ptr<rocksdb_iterator_t>> owned;
        for (size_t i = 0; i < count; ++i) {
            std::unique_ptr<rocksdb_iterator_t> iterator(rocksdb_create_iterator_cf(db, &reads, families[i]));
            if (!iterator) return Status::Incomplete("iterator allocation failed");
            if (!iterator->error.ok()) return iterator->error;
            owned.push_back(std::move(iterator));
        }
        for (size_t i = 0; i < count; ++i) iterators[i] = owned[i].release();
        return Status{};
    }));
}
void rocksdb_iter_destroy(rocksdb_iterator_t* iterator) { Destroy(iterator); }
unsigned char rocksdb_iter_valid(const rocksdb_iterator_t* iterator) {
    bool valid = false;
    const auto status = Guard([&] { if (!iterator || !iterator->error.ok() || !iterator->value) return Invalid("invalid iterator");
        auto ready = Ready(iterator->state); if (!ready.ok()) return ready; valid = iterator->value->Valid(); return Status{}; });
    return status.ok() && valid;
}
void rocksdb_iter_seek_to_first(rocksdb_iterator_t* iterator) { Position(iterator, [&] { iterator->value->SeekToFirst(); return iterator->value->status(); }); }
void rocksdb_iter_seek_to_last(rocksdb_iterator_t* iterator) { Position(iterator, [&] { iterator->value->SeekToLast(); return iterator->value->status(); }); }
void rocksdb_iter_seek(rocksdb_iterator_t* iterator, const char* key, size_t size) {
    Position(iterator, [&] { if (!Valid(key, size)) return Invalid("invalid seek bytes"); iterator->value->Seek(Slice(key, size)); return iterator->value->status(); });
}
void rocksdb_iter_seek_for_prev(rocksdb_iterator_t* iterator, const char* key, size_t size) {
    Position(iterator, [&] { if (!Valid(key, size)) return Invalid("invalid seek bytes"); iterator->value->SeekForPrev(Slice(key, size)); return iterator->value->status(); });
}
void rocksdb_iter_next(rocksdb_iterator_t* iterator) {
    Position(iterator, [&] { if (!iterator->value->Valid()) return Invalid("iterator is not positioned"); iterator->value->Next(); return iterator->value->status(); });
}
void rocksdb_iter_prev(rocksdb_iterator_t* iterator) {
    Position(iterator, [&] { if (!iterator->value->Valid()) return Invalid("iterator is not positioned"); iterator->value->Prev(); return iterator->value->status(); });
}
const char* rocksdb_iter_key(const rocksdb_iterator_t* iterator, size_t* size) {
    if (size) *size = 0;
    const char* result = nullptr;
    Log(Guard([&] { if (!size || !rocksdb_iter_valid(iterator)) return Invalid("invalid iterator position");
        auto key = iterator->value->key(); *size = key.size(); result = key.empty() ? "" : key.data(); return Status{}; })); return result;
}
const char* rocksdb_iter_value(const rocksdb_iterator_t* iterator, size_t* size) {
    if (size) *size = 0;
    const char* result = nullptr;
    Log(Guard([&] { if (!size || !rocksdb_iter_valid(iterator)) return Invalid("invalid iterator position");
        auto value = iterator->value->value(); *size = value.size(); result = value.empty() ? "" : value.data(); return Status{}; })); return result;
}
void rocksdb_iter_get_error(const rocksdb_iterator_t* iterator, char** error) {
    Error(error, Guard([&] { if (!iterator) return Invalid("null iterator"); auto status = Ready(iterator->state);
        if (!status.ok()) return status;
        if (!iterator->error.ok()) return iterator->error;
        return iterator->value ? iterator->value->status() : Invalid("missing iterator");
    }));
}
void rocksdb_iter_refresh(const rocksdb_iterator_t* iterator, char** error) {
    auto status = Guard([&] { if (!iterator) return Invalid("null iterator");
        if (iterator->options.snapshot) return Unsupported("iterator Refresh with an explicit snapshot is unsupported");
        return Refresh(iterator);
    });
    Error(error, status); if (iterator) iterator->error = std::move(status);
}
} // extern C
namespace {
void Varint(std::string& out, uint32_t value) {
    while (value >= 128) { out.push_back(static_cast<char>((value & 127) | 128)); value >>= 7; }
    out.push_back(static_cast<char>(value));
}
void EncodedSlice(std::string& out, Slice value) {
    if (value.size() > UINT32_MAX) throw std::length_error("batch record too large");
    Varint(out, static_cast<uint32_t>(value.size())); if (value.size()) out.append(value.data(), value.size());
}
Status EncodeBatch(const axiom::WriteBatch& batch, std::string* output) {
    struct Encoder final : axiom::WriteBatch::Handler {
        std::string data = std::string(12, '\0');
        Status Record(axiom::WriteBatch::Type type, uint32_t family, Slice key, Slice value) override {
            unsigned char tag = 0;
            switch (type) {
                case axiom::WriteBatch::Type::kPut: tag = family ? 5 : 1; break;
                case axiom::WriteBatch::Type::kDelete: tag = family ? 4 : 0; break;
                case axiom::WriteBatch::Type::kMerge: tag = family ? 6 : 2; break;
                case axiom::WriteBatch::Type::kDeleteRange: tag = family ? 14 : 15; break;
            }
            data.push_back(static_cast<char>(tag)); if (family) Varint(data, family); EncodedSlice(data, key);
            if (type != axiom::WriteBatch::Type::kDelete) EncodedSlice(data, value);
            return {};
        }
    } encoder;
    auto status = batch.Iterate(encoder); if (!status.ok()) return status;
    for (unsigned i = 0; i < 4; ++i) encoder.data[8 + i] = static_cast<char>(batch.Count() >> (8 * i));
    *output = std::move(encoder.data); return {};
}
bool DecodeVarint(const unsigned char*& p, const unsigned char* end, uint32_t* output) {
    uint32_t value = 0;
    for (unsigned shift = 0; shift <= 28; shift += 7) {
        if (p == end) return false;
        const uint32_t byte = *p++; if (shift == 28 && byte > 15) return false;
        value |= (byte & 127) << shift;
        if (!(byte & 128)) { *output = value; return true; }
    }
    return false;
}
bool DecodeSlice(const unsigned char*& p, const unsigned char* end, Slice* value) {
    uint32_t size = 0;
    if (!DecodeVarint(p, end, &size) || static_cast<size_t>(end - p) < size) return false;
    *value = {p, size}; p += size; return true;
}
Status DecodeBatch(const char* data, size_t size, axiom::WriteBatch* out) {
    if (!data || size < 12) return Status::Corruption("truncated RocksDB write batch");
    const auto* begin = reinterpret_cast<const unsigned char*>(data);
    const auto* p = begin + 12; const auto* end = begin + size;
    uint32_t count = 0;
    for (unsigned i = 0; i < 4; ++i) count |= static_cast<uint32_t>(begin[8 + i]) << (8 * i);
    axiom::WriteBatch decoded;
    for (uint32_t i = 0; i < count; ++i) {
        if (p == end) return Status::Corruption("missing batch record");
        const unsigned char tag = *p++; uint32_t family = 0; Slice key, value;
        if (tag != 0 && tag != 1 && tag != 2 && tag != 4 && tag != 5 && tag != 6 && tag != 14 && tag != 15)
            return Unsupported("unsupported RocksDB batch record tag");
        if ((tag == 4 || tag == 5 || tag == 6 || tag == 14) && !DecodeVarint(p, end, &family)) return Status::Corruption("invalid batch family id");
        if (!DecodeSlice(p, end, &key)) return Status::Corruption("invalid batch key");
        if (tag != 0 && tag != 4 && !DecodeSlice(p, end, &value)) return Status::Corruption("invalid batch value");
        Status status;
        if (tag == 0 || tag == 4) status = decoded.Delete(key, family);
        else if (tag == 1 || tag == 5) status = decoded.Put(key, value, family);
        else if (tag == 2 || tag == 6) status = decoded.Merge(key, value, family);
        else status = decoded.DeleteRange(key, value, family);
        if (!status.ok()) return status;
    }
    if (p != end) return Status::Corruption("trailing RocksDB batch bytes");
    *out = std::move(decoded); return {};
}
template<class F> void BatchAppend(rocksdb_writebatch_t* batch, const rocksdb_column_family_handle_t* family, F&& f) noexcept {
    if (!batch || !batch->error.ok()) return;
    batch->error = Guard([&] {
        if (family) { auto ready = Ready(family->state); if (!ready.ok()) return ready; }
        auto status = f(); if (status.ok()) batch->encoded.clear(); return status;
    });
}
}
extern "C" {
rocksdb_writebatch_t* rocksdb_writebatch_create(void) { return New<rocksdb_writebatch_t>(); }
rocksdb_writebatch_t* rocksdb_writebatch_create_from(const char* bytes, size_t size) {
    auto batch = New<rocksdb_writebatch_t>();
    if (batch) batch->error = Guard([&] { return DecodeBatch(bytes, size, &batch->value); });
    return batch;
}
void rocksdb_writebatch_destroy(rocksdb_writebatch_t* batch) { Destroy(batch); }
void rocksdb_writebatch_clear(rocksdb_writebatch_t* batch) {
    if (batch) batch->error = Guard([&] { batch->value.Clear(); batch->encoded.clear(); batch->savepoints.clear(); return Status{}; });
}
int rocksdb_writebatch_count(rocksdb_writebatch_t* batch) {
    if (!batch) return 0;
    return batch->value.Count() > static_cast<uint32_t>(INT32_MAX) ? INT32_MAX : static_cast<int>(batch->value.Count());
}
#define BATCH_VALUE(name, method) \
void rocksdb_writebatch_##name##_cf(rocksdb_writebatch_t* batch, rocksdb_column_family_handle_t* family, \
    const char* key, size_t key_size, const char* value, size_t value_size) { \
    BatchAppend(batch, family, [&] { \
        if (!Valid(key, key_size) || !Valid(value, value_size)) return Invalid("invalid batch bytes"); \
        return family ? batch->value.method(*family->value, Slice(key, key_size), Slice(value, value_size)) : \
                        batch->value.method(Slice(key, key_size), Slice(value, value_size)); \
    }); \
} \
void rocksdb_writebatch_##name(rocksdb_writebatch_t* batch, const char* key, size_t key_size, const char* value, size_t value_size) { \
    rocksdb_writebatch_##name##_cf(batch, nullptr, key, key_size, value, value_size); \
}
BATCH_VALUE(put, Put)
BATCH_VALUE(merge, Merge)
BATCH_VALUE(delete_range, DeleteRange)
#undef BATCH_VALUE
void rocksdb_writebatch_delete_cf(rocksdb_writebatch_t* batch, rocksdb_column_family_handle_t* family, const char* key, size_t size) {
    BatchAppend(batch, family, [&] { if (!Valid(key, size)) return Invalid("invalid batch key");
        return family ? batch->value.Delete(*family->value, Slice(key, size)) : batch->value.Delete(Slice(key, size)); });
}
void rocksdb_writebatch_delete(rocksdb_writebatch_t* batch, const char* key, size_t size) { rocksdb_writebatch_delete_cf(batch, nullptr, key, size); }
void rocksdb_write(rocksdb_t* db, const rocksdb_writeoptions_t* options, rocksdb_writebatch_t* batch, char** error) {
    Error(error, Guard([&] { auto state = Owner(db); auto status = Ready(state); if (!status.ok()) return status;
        if (!batch) return Invalid("null batch");
        if (!batch->error.ok()) return batch->error;
        axiom::WriteOptions writes; status = Writes(options, &writes); return status.ok() ? state->db->Write(writes, batch->value) : status; }));
}
const char* rocksdb_writebatch_data(rocksdb_writebatch_t* batch, size_t* size) {
    if (size) *size = 0;
    if (!batch || !size || !batch->error.ok()) return nullptr;
    batch->error = Guard([&] { return EncodeBatch(batch->value, &batch->encoded); });
    if (!batch->error.ok()) return nullptr;
    *size = batch->encoded.size(); return batch->encoded.data();
}
void axiom_rocksdb_writebatch_get_error(const rocksdb_writebatch_t* batch, char** error) {
    Error(error, Guard([&] { return batch ? batch->error : Invalid("null batch"); }));
}
void rocksdb_writebatch_set_save_point(rocksdb_writebatch_t* batch) {
    if (batch && batch->error.ok()) batch->error = Guard([&] { batch->savepoints.push_back(batch->value); return Status{}; });
}
void rocksdb_writebatch_rollback_to_save_point(rocksdb_writebatch_t* batch, char** error) {
    Error(error, Guard([&] {
        if (!batch) return Invalid("null batch");
        if (batch->savepoints.empty()) return Status::NotFound("no write batch savepoint");
        batch->value = std::move(batch->savepoints.back()); batch->savepoints.pop_back(); batch->encoded.clear(); batch->error = {}; return Status{};
    }));
}
void rocksdb_writebatch_pop_save_point(rocksdb_writebatch_t* batch, char** error) {
    Error(error, Guard([&] { if (!batch) return Invalid("null batch"); if (batch->savepoints.empty()) return Status::NotFound("no write batch savepoint");
        batch->savepoints.pop_back(); return Status{}; }));
}
void rocksdb_writebatch_iterate(rocksdb_writebatch_t* batch, void* context,
    void (*put)(void*, const char*, size_t, const char*, size_t), void (*deleted)(void*, const char*, size_t)) {
    if (!batch || !batch->error.ok()) return;
    batch->error = Guard([&] {
        struct Visitor final : axiom::WriteBatch::Handler {
            void* context_; decltype(put) put_; decltype(deleted) deleted_;
            Visitor(void* opaque, decltype(put) p, decltype(deleted) d) : context_(opaque), put_(p), deleted_(d) {}
            Status Record(axiom::WriteBatch::Type type, uint32_t family, Slice key, Slice value) override {
                if (family) return Unsupported("default-family batch visitor received a named family");
                if (type == axiom::WriteBatch::Type::kPut && put_) put_(context_, key.data(), key.size(), value.data(), value.size());
                else if (type == axiom::WriteBatch::Type::kDelete && deleted_) deleted_(context_, key.data(), key.size());
                else return Unsupported("batch visitor cannot represent this record type");
                return {};
            }
        } visitor(context, put, deleted);
        return batch->value.Iterate(visitor);
    });
}
void rocksdb_writebatch_iterate_cf(rocksdb_writebatch_t* batch, void* context,
    void (*put)(void*, uint32_t, const char*, size_t, const char*, size_t),
    void (*deleted)(void*, uint32_t, const char*, size_t),
    void (*merge)(void*, uint32_t, const char*, size_t, const char*, size_t)) {
    if (!batch || !batch->error.ok()) return;
    batch->error = Guard([&] {
        struct Visitor final : axiom::WriteBatch::Handler {
            void* context_; decltype(put) put_; decltype(deleted) deleted_; decltype(merge) merge_;
            Visitor(void* opaque, decltype(put) p, decltype(deleted) d, decltype(merge) m) : context_(opaque), put_(p), deleted_(d), merge_(m) {}
            Status Record(axiom::WriteBatch::Type type, uint32_t family, Slice key, Slice value) override {
                if (type == axiom::WriteBatch::Type::kPut && put_) put_(context_, family, key.data(), key.size(), value.data(), value.size());
                else if (type == axiom::WriteBatch::Type::kDelete && deleted_) deleted_(context_, family, key.data(), key.size());
                else if (type == axiom::WriteBatch::Type::kMerge && merge_) merge_(context_, family, key.data(), key.size(), value.data(), value.size());
                else return Unsupported("batch visitor cannot represent this record type");
                return {};
            }
        } visitor(context, put, deleted, merge);
        return batch->value.Iterate(visitor);
    });
}
} // extern C
namespace {
const char* Property(const char* name) noexcept {
    if (!name) return nullptr;
    if (!std::strcmp(name, "rocksdb.num-immutable-mem-table")) return "axiom.immutable-memtable-sets";
    if (!std::strcmp(name, "rocksdb.num-snapshots")) return "axiom.num-snapshots";
    if (!std::strcmp(name, "rocksdb.stats")) return "axiom.stats";
    return !std::strncmp(name, "axiom.", 6) ? name : nullptr;
}
}
extern "C" {
int rocksdb_property_int_cf(rocksdb_t* db, rocksdb_column_family_handle_t* family, const char* name, uint64_t* value) {
    if (value) *value = 0;
    const auto status = Guard([&] {
        auto state = Owner(db); const axiom::ColumnFamilyHandle* native;
        auto ready = Family(state, family, &native); if (!ready.ok()) return ready;
        const char* mapped = Property(name);
        if (!value || !mapped) return Invalid("unknown property or null output");
        // The exposed properties are documented DB-wide counters, even through _cf.
        return state->db->GetIntProperty(mapped, value) ? Status{} : Status::NotFound();
    }); return status.ok() ? 0 : -1;
}
int rocksdb_property_int(rocksdb_t* db, const char* name, uint64_t* value) { return rocksdb_property_int_cf(db, nullptr, name, value); }
char* rocksdb_property_value_cf(rocksdb_t* db, rocksdb_column_family_handle_t* family, const char* name) {
    char* out = nullptr;
    Log(Guard([&] {
        auto state = Owner(db); const axiom::ColumnFamilyHandle* native; auto ready = Family(state, family, &native); if (!ready.ok()) return ready;
        const char* mapped = Property(name); if (!mapped) return Status{};
        std::string result;
        if (!state->db->GetProperty(mapped, &result)) {
            uint64_t number = 0; if (!state->db->GetIntProperty(mapped, &number)) return Status{};
            result = std::to_string(number);
        }
        out = Copy(result, true); return Status{};
    })); return out;
}
char* rocksdb_property_value(rocksdb_t* db, const char* name) { return rocksdb_property_value_cf(db, nullptr, name); }
void rocksdb_flush(rocksdb_t* db, const rocksdb_flushoptions_t* options, char** error) {
    Error(error, Guard([&] { auto state = Owner(db); auto status = Ready(state); if (!status.ok()) return status;
        if (options && !options->wait) Warn("flush.wait=false (native Flush waits for completion)");
        return state->db->Flush();
    }));
}
void rocksdb_flush_cf(rocksdb_t* db, const rocksdb_flushoptions_t* options, rocksdb_column_family_handle_t* family, char** error) {
    auto status = Guard([&] { const axiom::ColumnFamilyHandle* native; return Family(Owner(db), family, &native); });
    if (!status.ok()) { Error(error, status); return; }
    Warn("flush_cf scope (native Flush covers the shared database)"); rocksdb_flush(db, options, error);
}
void rocksdb_flush_wal(rocksdb_t* db, unsigned char sync, char** error) {
    Error(error, Guard([&] { auto state = Owner(db); auto status = Ready(state); if (!status.ok()) return status;
        if (!sync) Warn("flush_wal sync=false (native prefix barrier provides durability)");
        return state->db->SyncWAL();
    }));
}
void rocksdb_compact_range_cf(rocksdb_t* db, rocksdb_column_family_handle_t* family,
    const char* begin, size_t begin_size, const char* end, size_t end_size) {
    Log(Guard([&] {
        if (!Valid(begin, begin_size) || !Valid(end, end_size)) return Invalid("invalid compaction bounds");
        auto state = Owner(db); const axiom::ColumnFamilyHandle* native; auto status = Family(state, family, &native); if (!status.ok()) return status;
        return state->db->CompactRange(*native, begin ? std::optional<Slice>(Slice(begin, begin_size)) : std::nullopt,
            end ? std::optional<Slice>(Slice(end, end_size)) : std::nullopt);
    }));
}
void rocksdb_compact_range(rocksdb_t* db, const char* begin, size_t begin_size, const char* end, size_t end_size) {
    rocksdb_compact_range_cf(db, nullptr, begin, begin_size, end, end_size);
}
rocksdb_checkpoint_t* rocksdb_checkpoint_object_create(rocksdb_t* db, char** error) {
    rocksdb_checkpoint_t* out = nullptr;
    Error(error, Guard([&] { auto state = Owner(db); auto status = Ready(state); if (!status.ok()) return status;
        auto result = std::make_unique<rocksdb_checkpoint_t>(); result->state = state; out = result.release(); return Status{}; })); return out;
}
void rocksdb_checkpoint_create(rocksdb_checkpoint_t* checkpoint, const char* directory, uint64_t log_size_for_flush, char** error) {
    Error(error, Guard([&] { if (!checkpoint || !directory) return Invalid("null checkpoint or directory");
        auto status = Ready(checkpoint->state); if (!status.ok()) return status;
        if (log_size_for_flush) Warn("checkpoint.log_size_for_flush (native consistent capture)");
        return checkpoint->state->db->CreateCheckpoint(directory); }));
}
void rocksdb_checkpoint_object_destroy(rocksdb_checkpoint_t* checkpoint) { Destroy(checkpoint); }
void rocksdb_destroy_db(const rocksdb_options_t*, const char* name, char** error) {
    Error(error, Guard([&] {
        if (!name || !*name) return Invalid("invalid destroy path");
        if (!std::filesystem::exists(name)) return Status{};
        State lock; auto status = DirectoryLock(name, false, &lock.directory_fd); if (!status.ok()) return status;
        if (std::filesystem::is_empty(name)) { std::filesystem::remove(name); return Status{}; }
        // Refuse unrelated data and raw-device paths. The namespace belongs to
        // the caller; all DB users must be closed, including native API users.
        if (!std::filesystem::is_regular_file(std::filesystem::path(name) / "IDENTITY") ||
            !std::filesystem::is_regular_file(std::filesystem::path(name) / "CFREGISTRY"))
            return Invalid("destroy path is not an identified Axiom directory database");
        axiom::Options recorded; status = axiom::LoadOptions(name, &recorded); if (!status.ok()) return status;
        std::vector<std::filesystem::path> paths;
        const std::set<std::string> metadata = {"IDENTITY", "IDENTITY.tmp", "CFREGISTRY", "CFREGISTRY.tmp", "CURRENT_OPTIONS", "CURRENT_OPTIONS.tmp", "OPTIONS.tmp", "CHECKPOINT", "file-numbers.meta", "file-numbers.meta.tmp", "layout.meta", "layout.meta.tmp", "trlmap_layout.log", "wal-flush-coverage.meta", "wal-flush-coverage.meta.tmp"};
        for (const auto& entry : std::filesystem::directory_iterator(name)) {
            const auto filename = entry.path().filename().string();
            if (entry.is_symlink() || !entry.is_regular_file() ||
                (!metadata.count(filename) && filename.rfind("bucket-", 0) != 0 && filename.rfind("wal-", 0) != 0 && filename.rfind("OPTIONS-", 0) != 0))
                return Invalid("destroy refuses an unrecognized entry in the database directory");
            paths.push_back(entry.path());
        }
        for (const auto& path : paths) std::filesystem::remove(path);
        std::filesystem::remove(name); return Status{};
    }));
}
} // extern C
