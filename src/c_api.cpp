#include "axiom/c.h"
#include "axiom/db.h"
#include "axiom/backup.h"
#include "axiom/statistics.h"
#include "axiom/logger.h"
#include "axiom/sst_file_writer.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <optional>
#include <stdexcept>
#include <utility>

namespace {
axiom_status_t Status(uint32_t code = AXIOM_OK, const char* message = "") noexcept {
    axiom_status_t result{};
    result.code = code;
    size_t n = 0;
    if (message) {
        while (n + 1 < sizeof(result.message) && message[n]) ++n;
        std::memcpy(result.message, message, n);
    }
    return result;
}
axiom_status_t Convert(const axiom::Status& status) noexcept {
    using Code = axiom::Status::Code;
    uint32_t code;
    switch (status.code()) {
        case Code::kOk: code = AXIOM_OK; break;
        case Code::kNotFound: code = AXIOM_NOT_FOUND; break;
        case Code::kCorruption: code = AXIOM_CORRUPTION; break;
        case Code::kIOError: code = AXIOM_IO_ERROR; break;
        case Code::kInvalidArgument: code = AXIOM_INVALID_ARGUMENT; break;
        case Code::kBusy: code = AXIOM_BUSY; break;
        case Code::kTimedOut: code = AXIOM_TIMED_OUT; break;
        case Code::kAborted: code = AXIOM_ABORTED; break;
        case Code::kIncomplete: code = AXIOM_INCOMPLETE; break;
        case Code::kShutdownInProgress: code = AXIOM_SHUTDOWN_IN_PROGRESS; break;
        case Code::kNotSupported: code = AXIOM_NOT_SUPPORTED; break;
        default: code = AXIOM_INCOMPLETE; break;
    }
    return Status(code, status.message().c_str());
}
uint32_t ErrorCode(const std::error_code& error) noexcept {
    if (error == std::errc::illegal_byte_sequence) return AXIOM_CORRUPTION;
    if (error == std::errc::invalid_argument || error == std::errc::value_too_large) return AXIOM_INVALID_ARGUMENT;
    if (error == std::errc::resource_unavailable_try_again || error == std::errc::device_or_resource_busy) return AXIOM_BUSY;
    if (error == std::errc::timed_out) return AXIOM_TIMED_OUT;
    if (error == std::errc::operation_not_supported) return AXIOM_NOT_SUPPORTED;
    if (error == std::errc::operation_canceled) return AXIOM_ABORTED;
    if (error == std::errc::operation_in_progress) return AXIOM_INCOMPLETE;
    return AXIOM_IO_ERROR;
}
template<class Function> axiom_status_t Guard(Function&& function) noexcept {
    try { return function(); }
    catch (const std::system_error& error) { return Status(ErrorCode(error.code()), error.what()); }
    catch (const std::invalid_argument& error) { return Status(AXIOM_INVALID_ARGUMENT, error.what()); }
    catch (const std::length_error& error) { return Status(AXIOM_INVALID_ARGUMENT, error.what()); }
    catch (const std::bad_alloc&) { return Status(AXIOM_INCOMPLETE, "allocation failed; operation outcome may be uncertain"); }
    catch (const std::exception& error) { return Status(AXIOM_INCOMPLETE, error.what()); }
    catch (...) { return Status(AXIOM_INCOMPLETE, "unknown C++ exception; operation outcome may be uncertain"); }
}
template<class Type> void Destroy(Type* object) noexcept {
    try { delete object; } catch (...) { /* Destruction cannot report an error. */ }
}
axiom_status_t Invalid(const char* message) noexcept { return Status(AXIOM_INVALID_ARGUMENT, message); }
bool Valid(axiom_slice_t slice) noexcept { return slice.data || slice.size == 0; }
axiom::Slice Slice(axiom_slice_t slice) noexcept {
    return {static_cast<const char*>(slice.data), slice.size};
}
std::string String(axiom_slice_t slice) {
    return {slice.size ? static_cast<const char*>(slice.data) : "", slice.size};
}
axiom_slice_t Borrow(axiom::Slice value) noexcept { return {value.data(), value.size()}; }

// Children retain storage lifetime, not authority to use a closed database.
// Close/destroy are externally synchronized with operations, as documented.
struct State {
    std::unique_ptr<axiom::DB> database;
    std::atomic<unsigned> lifecycle{0}; // 0=open, 1=shutdown requested, 2=closed
    axiom_status_t close_status{};
};
axiom_status_t Ready(const std::shared_ptr<State>& state) noexcept {
    if (!state || !state->database) return Invalid("null database");
    if (state->lifecycle.load(std::memory_order_acquire) != 0)
        return Status(AXIOM_SHUTDOWN_IN_PROGRESS, "database is shutting down or closed");
    return Status();
}
axiom_status_t CopyBuffer(axiom::Slice bytes, axiom_buffer_t* out) {
    if (bytes.empty()) return Status();
    void* allocation = std::malloc(bytes.size());
    if (!allocation) return Status(AXIOM_INCOMPLETE, "result allocation failed");
    std::memcpy(allocation, bytes.data(), bytes.size());
    *out = {allocation, bytes.size()};
    return Status();
}
} // namespace

struct axiom_options { axiom::Options value; };
struct axiom_writeoptions { axiom::WriteOptions value; };
struct axiom_transactionoptions { axiom::TransactionOptions value; };
struct axiom_db { std::shared_ptr<State> state; };
struct axiom_column_family {
    std::shared_ptr<State> state;
    std::unique_ptr<axiom::ColumnFamilyHandle> value;
};
struct axiom_column_families { std::vector<axiom::ColumnFamilyDescriptor> value; };
struct axiom_snapshot { std::shared_ptr<State> state; axiom::Snapshot value; };
struct axiom_readoptions {
    std::shared_ptr<State> snapshot_state;
    axiom::Snapshot snapshot;
    std::optional<std::string> lower, upper;
    bool prefix = false;
};
struct axiom_iterator {
    std::shared_ptr<State> state;
    std::unique_ptr<axiom::Iterator> value;
    mutable axiom_status_t boundary_status{};
};
struct axiom_writebatch { std::shared_ptr<State> state; axiom::WriteBatch value; };
struct axiom_transaction { std::shared_ptr<State> state; std::unique_ptr<axiom::Transaction> value; };

struct axiom_logger { std::shared_ptr<axiom::Logger> value; };
struct axiom_statistics { axiom::StatisticsSnapshot value; };
struct axiom_ingestoptions { axiom::IngestOptions value; };
struct axiom_exportoptions { std::shared_ptr<State> snapshot_state; axiom::ExportRangeOptions value; };
struct axiom_sstoptions { axiom::SstFileOptions value; };
struct axiom_backup_engine { std::unique_ptr<axiom::BackupEngine> value; };
struct axiom_backup_infos { std::vector<axiom::BackupInfo> value; };
struct axiom_column_family_options { axiom::ColumnFamilyOptions value; };
struct axiom_merge_operator { std::shared_ptr<const axiom::MergeOperator> value; };
struct axiom_compaction_filter { std::shared_ptr<const axiom::CompactionFilter> value; };
struct axiom_clock { std::shared_ptr<const axiom::Clock> value; };

namespace {
axiom_status_t Ready(const axiom_db_t* db) noexcept {
    return db ? Ready(db->state) : Invalid("null database");
}
axiom_status_t Family(const std::shared_ptr<State>& state, const axiom_column_family_t* family,
                      const axiom::ColumnFamilyHandle** out) noexcept {
    auto status = Ready(state);
    if (status.code != AXIOM_OK) return status;
    if (family && family->state != state) return Invalid("column family belongs to another database");
    *out = family ? family->value.get() : &state->database->DefaultColumnFamily();
    return Status();
}
axiom_status_t Read(const std::shared_ptr<State>& state, const axiom_readoptions_t* options,
                    axiom::ReadOptions* out) {
    if (!options) return Status();
    if (options->snapshot_state && options->snapshot_state != state)
        return Invalid("snapshot belongs to another database");
    out->snapshot = options->snapshot;
    if (options->lower) out->iterate_lower_bound = axiom::Slice(*options->lower);
    if (options->upper) out->iterate_upper_bound = axiom::Slice(*options->upper);
    out->prefix_same_as_start = options->prefix;
    return Status();
}
axiom::WriteOptions Writes(const axiom_writeoptions_t* options) {
    return options ? options->value : axiom::WriteOptions{};
}
axiom_status_t IteratorReady(const axiom_iterator_t* iterator) noexcept {
    return iterator ? Ready(iterator->state) : Invalid("null iterator");
}
template<class Function> axiom_status_t IteratorCall(axiom_iterator_t* iterator, Function&& function) noexcept {
    const auto status = Guard(std::forward<Function>(function));
    if (iterator) iterator->boundary_status = status;
    return status;
}
template<class Type> axiom_status_t Create(Type** out) {
    if (!out) return Invalid("null output handle");
    *out = nullptr;
    return Guard([&] { *out = new Type; return Status(); });
}

axiom_status_t TransactionFamily(axiom_transaction_t* transaction, const axiom_column_family_t* family,
                                  const axiom::ColumnFamilyHandle** out) {
    return transaction ? Family(transaction->state, family, out) : Invalid("null transaction");
}
axiom_status_t TransactionRead(axiom_transaction_t* transaction, const axiom_column_family_t* family,
                                axiom_slice_t key, axiom_buffer_t* out, bool update) {
    if (!out) return Invalid("null value output");
    *out = {};
    return Guard([&] {
        if (!Valid(key)) return Invalid("invalid transaction key");
        const axiom::ColumnFamilyHandle* native;
        auto status = TransactionFamily(transaction, family, &native);
        if (status.code != AXIOM_OK) return status;
        std::vector<uint8_t> value;
        const auto result = update ? transaction->value->GetForUpdate(*native, Slice(key), &value) :
                                     transaction->value->Get(*native, Slice(key), &value);
        return result.ok() ? CopyBuffer({value.data(), value.size()}, out) : Convert(result);
    });
}
axiom_status_t TransactionReadMany(axiom_transaction_t* transaction,
    const axiom_column_family_t* const* families, const axiom_slice_t* keys,
    size_t count, axiom_result_t* results, bool update) {
    if (count && !results) return Invalid("null MultiGet result array");
    if (count > std::numeric_limits<size_t>::max() / sizeof(axiom_result_t)) return Invalid("MultiGet count overflow");
    for (size_t i = 0; i < count; ++i) results[i] = {};
    const auto setup = Guard([&] {
        if (!transaction) return Invalid("null transaction");
        auto status = Ready(transaction->state);
        if (status.code != AXIOM_OK) return status;
        if (count && !keys) return Invalid("null MultiGet keys");
        std::vector<axiom::Slice> slices(count);
        std::vector<const axiom::ColumnFamilyHandle*> native_families(count);
        std::vector<std::vector<uint8_t>> values(count);
        std::vector<axiom::Status> statuses(count);
        for (size_t i = 0; i < count; ++i) {
            slices[i] = Slice(keys[i]);
            auto family_status = Family(transaction->state, families ? families[i] : nullptr, &native_families[i]);
            if (family_status.code != AXIOM_OK) results[i].status = family_status;
        }
        auto native = update ? transaction->value->MultiGetForUpdate(native_families.data(), slices.data(), count, values.data(), statuses.data()) :
                               transaction->value->MultiGet(native_families.data(), slices.data(), count, values.data(), statuses.data());
        if (!native.ok()) return Convert(native);
        for (size_t i = 0; i < count; ++i) {
            if (results[i].status.code != AXIOM_OK) continue;
            results[i].status = Convert(statuses[i]);
            if (statuses[i].ok()) results[i].status = CopyBuffer({values[i].data(), values[i].size()}, &results[i].value);
        }
        return Status();
    });
    if (setup.code != AXIOM_OK) {
        axiom_results_free(results, count);
        for (size_t i = 0; i < count; ++i) results[i].status = setup;
    }
    return setup;
}
axiom::Status NativeStatus(const axiom_status_t& status) {
    static constexpr axiom::Status::Code codes[] = {
        axiom::Status::Code::kOk, axiom::Status::Code::kNotFound, axiom::Status::Code::kCorruption,
        axiom::Status::Code::kIOError, axiom::Status::Code::kInvalidArgument, axiom::Status::Code::kBusy,
        axiom::Status::Code::kTimedOut, axiom::Status::Code::kAborted, axiom::Status::Code::kIncomplete,
        axiom::Status::Code::kShutdownInProgress, axiom::Status::Code::kNotSupported
    };
    if (status.code >= sizeof(codes) / sizeof(*codes)) return axiom::Status::InvalidArgument("callback returned an invalid status code");
    if (status.code == AXIOM_OK) return {};
    size_t size = 0;
    while (size < sizeof(status.message) && status.message[size]) ++size;
    return {codes[status.code], std::string(status.message, size)};
}
template<class Function> axiom::Status NativeGuard(Function&& function) noexcept {
    try { return NativeStatus(Guard(std::forward<Function>(function))); }
    catch (...) { return {axiom::Status::Code::kIncomplete}; }
}
struct CallbackOwner {
    void* context;
    axiom_callback_destroy_fn destroy;
    bool armed = false;
    CallbackOwner(void* opaque, axiom_callback_destroy_fn cleanup) : context(opaque), destroy(cleanup) {}
    ~CallbackOwner() { if (armed && destroy) { try { destroy(context); } catch (...) {} } }
};
struct Emission {
    std::vector<uint8_t>* bytes;
    bool emitted = false;
    axiom_status_t status{};
    static axiom_status_t Emit(void* context, axiom_slice_t bytes) noexcept {
        auto& self = *static_cast<Emission*>(context);
        if (self.status.code != AXIOM_OK) return self.status;
        self.status = Guard([&] {
            if (self.emitted) return Invalid("callback emitted more than once");
            if (!Valid(bytes)) return Invalid("callback emitted invalid bytes");
            if (bytes.size) {
                const auto* begin = static_cast<const uint8_t*>(bytes.data);
                self.bytes->assign(begin, begin + bytes.size);
            } else self.bytes->clear();
            self.emitted = true;
            return Status();
        });
        return self.status;
    }
    axiom_status_t Finish(axiom_status_t callback, bool required) const noexcept {
        if (callback.code != AXIOM_OK) return callback;
        if (status.code != AXIOM_OK) return status;
        return emitted == required ? Status() : Invalid(required ? "callback did not emit a value" : "callback emitted an unexpected value");
    }
};
struct MergeAdapter final : axiom::MergeOperator {
    std::shared_ptr<CallbackOwner> owner;
    std::string name;
    axiom_partial_merge_fn partial;
    axiom_full_merge_fn full;
    MergeAdapter(std::shared_ptr<CallbackOwner> context_owner, const char* operator_name, axiom_partial_merge_fn partial_fn, axiom_full_merge_fn full_fn)
        : owner(std::move(context_owner)), name(operator_name), partial(partial_fn), full(full_fn) {}
    const char* Name() const override { return name.c_str(); }
    axiom::Status PartialMerge(axiom::Slice key, axiom::Slice older, axiom::Slice newer, std::vector<uint8_t>* out) const override {
        return NativeGuard([&] { Emission emit{out}; return emit.Finish(partial(owner->context, Borrow(key), Borrow(older), Borrow(newer), Emission::Emit, &emit), true); });
    }
    axiom::Status FullMerge(axiom::Slice key, const axiom::Slice* existing, axiom::Slice operand, std::vector<uint8_t>* out) const override {
        return NativeGuard([&] {
            Emission emit{out}; const auto value = existing ? Borrow(*existing) : axiom_slice_t{};
            return emit.Finish(full(owner->context, Borrow(key), existing ? &value : nullptr, Borrow(operand), Emission::Emit, &emit), true);
        });
    }
};
struct FilterAdapter final : axiom::CompactionFilter {
    std::shared_ptr<CallbackOwner> owner;
    std::string name;
    axiom_filter_fn filter;
    FilterAdapter(std::shared_ptr<CallbackOwner> context_owner, const char* filter_name, axiom_filter_fn filter_fn)
        : owner(std::move(context_owner)), name(filter_name), filter(filter_fn) {}
    const char* Name() const override { return name.c_str(); }
    axiom::Status Filter(const Context& context, axiom::Slice key, axiom::Slice value,
                         Decision* decision, std::vector<uint8_t>* out) const override {
        return NativeGuard([&] {
            Emission emit{out}; uint32_t choice = AXIOM_FILTER_KEEP;
            auto status = filter(owner->context, context.sequence, context.bottommost, Borrow(key), Borrow(value), &choice, Emission::Emit, &emit);
            if (status.code != AXIOM_OK) return status;
            switch (choice) {
                case AXIOM_FILTER_KEEP: *decision = Decision::kKeep; break;
                case AXIOM_FILTER_REMOVE: *decision = Decision::kRemove; break;
                case AXIOM_FILTER_CHANGE_VALUE: *decision = Decision::kChangeValue; break;
                default: return Invalid("callback returned an invalid filter decision");
            }
            return emit.Finish(status, choice == AXIOM_FILTER_CHANGE_VALUE);
        });
    }
};
struct ClockAdapter final : axiom::Clock {
    std::shared_ptr<CallbackOwner> owner;
    axiom_clock_now_fn now;
    ClockAdapter(std::shared_ptr<CallbackOwner> context_owner, axiom_clock_now_fn now_fn) : owner(std::move(context_owner)), now(now_fn) {}
    uint64_t NowMicros() const noexcept override { return now(owner->context); }
};
struct LoggerAdapter final : axiom::Logger {
    std::shared_ptr<CallbackOwner> owner;
    axiom_logger_write_fn write;
    axiom_logger_flush_fn flush;
    LoggerAdapter(std::shared_ptr<CallbackOwner> context_owner, axiom::LogLevel level,
                  axiom_logger_write_fn write_fn, axiom_logger_flush_fn flush_fn)
        : axiom::Logger(level), owner(std::move(context_owner)), write(write_fn), flush(flush_fn) {}
    axiom::Status Write(axiom::LogLevel level, std::string_view component, std::string_view message) override {
        return NativeStatus(write(owner->context, static_cast<uint32_t>(level),
            {component.data(), component.size()}, {message.data(), message.size()}));
    }
    axiom::Status FlushSink() override { return flush ? NativeStatus(flush(owner->context)) : axiom::Status{}; }
};
template<class Handle, class Adapter, class... Args>
axiom_status_t CreateCallback(Handle** out, void* context, axiom_callback_destroy_fn destroy, Args&&... args) {
    return Guard([&] {
        auto owner = std::make_shared<CallbackOwner>(context, destroy);
        auto handle = std::make_unique<Handle>();
        handle->value = std::make_shared<Adapter>(owner, std::forward<Args>(args)...);
        owner->armed = true;
        *out = handle.release();
        return Status();
    });
}
axiom_external_file_info_t ExternalInfo(const axiom::ExternalFileInfo& info) noexcept {
    return {info.point_records, info.range_tombstones, info.data_bytes};
}
axiom_backup_info_t BackupInfo(const axiom::BackupInfo& info) noexcept { return {info.id, info.files, info.bytes}; }
axiom::SstFileWriter::Source Source(axiom_sst_source_t source) {
    return [source](axiom::SstFileWriter::Record* record, bool* end) {
        return NativeGuard([&] {
            axiom_sst_record_t input{}; int ended = 0;
            auto status = source.next(source.context, &input, &ended);
            if (status.code != AXIOM_OK) return status;
            *end = ended != 0;
            if (*end) return Status();
            if (!Valid(input.key) || !Valid(input.value)) return Invalid("source returned invalid bytes");
            switch (input.type) {
                case AXIOM_SST_PUT: record->type = axiom::SstFileWriter::Record::Type::kPut; break;
                case AXIOM_SST_DELETE: record->type = axiom::SstFileWriter::Record::Type::kDelete; break;
                case AXIOM_SST_DELETE_RANGE: record->type = axiom::SstFileWriter::Record::Type::kDeleteRange; break;
                default: return Invalid("source returned an invalid record type");
            }
            record->key = Slice(input.key); record->value = Slice(input.value);
            return Status();
        });
    };
}
} // namespace

extern "C" {
uint32_t axiom_c_api_version(void) { return AXIOM_C_API_VERSION; }
void axiom_buffer_free(axiom_buffer_t* buffer) {
    if (buffer) { std::free(buffer->data); *buffer = {}; }
}
void axiom_results_free(axiom_result_t* results, size_t count) {
    if (results) for (size_t i = 0; i < count; ++i) axiom_buffer_free(&results[i].value);
}
axiom_status_t axiom_options_create(axiom_options_t** out) { return Create(out); }
void axiom_options_destroy(axiom_options_t* options) { Destroy(options); }
axiom_status_t axiom_options_load(axiom_options_t* options, const char* directory) {
    return Guard([&] {
        if (!options || !directory) return Invalid("null options or directory");
        auto loaded = options->value;
        auto status = axiom::LoadOptions(directory, &loaded);
        if (status.ok()) options->value = std::move(loaded);
        return Convert(status);
    });
}
#define AXIOM_SETTER(prefix, type, member, argument_type) \
axiom_status_t prefix##_set_##member(type* options, argument_type value) { \
    if (!options) return Invalid("null options"); \
    options->value.member = value; return Status(); \
}
AXIOM_SETTER(axiom_options, axiom_options_t, create_if_missing, int)
AXIOM_SETTER(axiom_options, axiom_options_t, error_if_exists, int)
AXIOM_SETTER(axiom_options, axiom_options_t, disable_wal, int)
AXIOM_SETTER(axiom_options, axiom_options_t, abort_on_invariant_violation, int)
AXIOM_SETTER(axiom_options, axiom_options_t, memory_budget_bytes, size_t)
AXIOM_SETTER(axiom_options, axiom_options_t, memtable_shards, uint32_t)
AXIOM_SETTER(axiom_options, axiom_options_t, adaptive_memtable_shards, int)
AXIOM_SETTER(axiom_options, axiom_options_t, memtable_bytes, size_t)
AXIOM_SETTER(axiom_options, axiom_options_t, flush_threads, uint32_t)
AXIOM_SETTER(axiom_options, axiom_options_t, compaction_threads, uint32_t)
AXIOM_SETTER(axiom_options, axiom_options_t, merge_partitions, uint32_t)
AXIOM_SETTER(axiom_options, axiom_options_t, k_l0, uint32_t)
AXIOM_SETTER(axiom_options, axiom_options_t, k_general, uint32_t)
AXIOM_SETTER(axiom_options, axiom_options_t, l0_generations, uint32_t)
AXIOM_SETTER(axiom_options, axiom_options_t, routing_bits, uint32_t)
AXIOM_SETTER(axiom_options, axiom_options_t, routing_lookahead_bits, uint32_t)
AXIOM_SETTER(axiom_options, axiom_options_t, routing_fill_target, double)
AXIOM_SETTER(axiom_options, axiom_options_t, align_small_records, int)
AXIOM_SETTER(axiom_writeoptions, axiom_writeoptions_t, sync, int)
AXIOM_SETTER(axiom_writeoptions, axiom_writeoptions_t, no_slowdown, int)
AXIOM_SETTER(axiom_writeoptions, axiom_writeoptions_t, lock_timeout_ms, int64_t)
#undef AXIOM_SETTER
axiom_status_t axiom_options_set_ttl_seconds(axiom_options_t* options, axiom_slice_t name, uint64_t seconds) {
    return Guard([&] {
        if (!options || !Valid(name)) return Invalid("null options or invalid family name");
        options->value.ttl_seconds[String(name)] = seconds;
        return Status();
    });
}
axiom_status_t axiom_writeoptions_create(axiom_writeoptions_t** out) { return Create(out); }
void axiom_writeoptions_destroy(axiom_writeoptions_t* options) { Destroy(options); }
axiom_status_t axiom_readoptions_create(axiom_readoptions_t** out) { return Create(out); }
void axiom_readoptions_destroy(axiom_readoptions_t* options) { Destroy(options); }
axiom_status_t axiom_readoptions_set_snapshot(axiom_readoptions_t* options, const axiom_snapshot_t* snapshot) {
    return Guard([&] {
        if (!options) return Invalid("null read options");
        if (snapshot) {
            auto status = Ready(snapshot->state);
            if (status.code != AXIOM_OK) return status;
            options->snapshot = snapshot->value;
            options->snapshot_state = snapshot->state;
        } else { options->snapshot = {}; options->snapshot_state.reset(); }
        return Status();
    });
}
axiom_status_t axiom_readoptions_set_lower_bound(axiom_readoptions_t* options, const axiom_slice_t* bound) {
    return Guard([&] {
        if (!options || (bound && !Valid(*bound))) return Invalid("null options or invalid lower bound");
        if (bound) options->lower = String(*bound); else options->lower.reset();
        return Status();
    });
}
axiom_status_t axiom_readoptions_set_upper_bound(axiom_readoptions_t* options, const axiom_slice_t* bound) {
    return Guard([&] {
        if (!options || (bound && !Valid(*bound))) return Invalid("null options or invalid upper bound");
        if (bound) options->upper = String(*bound); else options->upper.reset();
        return Status();
    });
}
axiom_status_t axiom_readoptions_set_prefix_same_as_start(axiom_readoptions_t* options, int value) {
    if (!options) return Invalid("null read options");
    options->prefix = value != 0;
    return Status();
}

axiom_status_t axiom_open(const axiom_options_t* options, const char* directory, axiom_db_t** out) {
    if (!out) return Invalid("null database output");
    *out = nullptr;
    return Guard([&] {
        if (!directory) return Invalid("null directory");
        auto handle = std::make_unique<axiom_db_t>();
        handle->state = std::make_shared<State>();
        const auto status = axiom::DB::Open(options ? options->value : axiom::Options{}, directory,
                                             &handle->state->database);
        if (!status.ok()) return Convert(status);
        *out = handle.release();
        return Status();
    });
}
axiom_status_t axiom_close(axiom_db_t* db) {
    if (!db || !db->state) return Invalid("null database");
    auto& state = *db->state;
    if (state.lifecycle.exchange(2, std::memory_order_acq_rel) != 2)
        state.close_status = Guard([&] { return Convert(state.database->Close()); });
    return state.close_status;
}
void axiom_destroy(axiom_db_t* db) {
    if (db) (void)axiom_close(db);
    Destroy(db);
}

axiom_status_t axiom_column_family_create(axiom_db_t* db, axiom_slice_t name, uint64_t ttl,
                                         axiom_column_family_t** out) {
    if (!out) return Invalid("null column family output");
    *out = nullptr;
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        if (!Valid(name)) return Invalid("invalid column family name");
        auto handle = std::make_unique<axiom_column_family_t>();
        handle->state = db->state;
        axiom::ColumnFamilyOptions options;
        options.ttl_seconds = ttl;
        const auto native = db->state->database->CreateColumnFamily(Slice(name), options, &handle->value);
        if (!native.ok()) return Convert(native);
        *out = handle.release();
        return Status();
    });
}
axiom_status_t axiom_column_family_get(axiom_db_t* db, axiom_slice_t name, axiom_column_family_t** out) {
    if (!out) return Invalid("null column family output");
    *out = nullptr;
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        if (!Valid(name)) return Invalid("invalid column family name");
        auto handle = std::make_unique<axiom_column_family_t>();
        handle->state = db->state;
        auto native = db->state->database->GetColumnFamily(Slice(name), &handle->value);
        if (!native.ok()) return Convert(native);
        *out = handle.release();
        return Status();
    });
}
axiom_status_t axiom_column_family_drop(axiom_db_t* db, const axiom_column_family_t* family) {
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        const axiom::ColumnFamilyHandle* native;
        status = Family(db->state, family, &native);
        return status.code == AXIOM_OK ? Convert(db->state->database->DropColumnFamily(*native)) : status;
    });
}
void axiom_column_family_destroy(axiom_column_family_t* family) { Destroy(family); }
axiom_status_t axiom_column_family_id(const axiom_column_family_t* family, uint32_t* out) {
    if (out) *out = 0;
    if (!family || !out) return Invalid("null family or id output");
    *out = family->value->id();
    return Status();
}
axiom_status_t axiom_column_family_name(const axiom_column_family_t* family, axiom_slice_t* out) {
    if (out) *out = {};
    if (!family || !out) return Invalid("null family or name output");
    *out = {family->value->name().data(), family->value->name().size()};
    return Status();
}
axiom_status_t axiom_column_family_list(axiom_db_t* db, axiom_column_families_t** out) {
    if (!out) return Invalid("null family list output");
    *out = nullptr;
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        auto list = std::make_unique<axiom_column_families_t>();
        auto native = db->state->database->ListColumnFamilies(&list->value);
        if (!native.ok()) return Convert(native);
        *out = list.release();
        return Status();
    });
}
void axiom_column_families_destroy(axiom_column_families_t* list) { Destroy(list); }
size_t axiom_column_families_count(const axiom_column_families_t* list) { return list ? list->value.size() : 0; }
axiom_status_t axiom_column_families_at(const axiom_column_families_t* list, size_t index,
                                      uint32_t* id, axiom_slice_t* name) {
    if (id) *id = 0;
    if (name) *name = {};
    if (!list || !id || !name || index >= list->value.size()) return Invalid("invalid family list index or output");
    const auto& entry = list->value[index];
    *id = entry.id;
    *name = {entry.name.data(), entry.name.size()};
    return Status();
}

axiom_status_t axiom_put(axiom_db_t* db, const axiom_writeoptions_t* options, const axiom_column_family_t* family,
                         axiom_slice_t key, axiom_slice_t value) {
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        if (!Valid(key) || !Valid(value)) return Invalid("invalid key or value");
        const axiom::ColumnFamilyHandle* native;
        status = Family(db->state, family, &native);
        return status.code == AXIOM_OK ? Convert(db->state->database->Put(Writes(options), *native, Slice(key), Slice(value))) : status;
    });
}
axiom_status_t axiom_delete(axiom_db_t* db, const axiom_writeoptions_t* options, const axiom_column_family_t* family,
                            axiom_slice_t key) {
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        if (!Valid(key)) return Invalid("invalid key");
        const axiom::ColumnFamilyHandle* native;
        status = Family(db->state, family, &native);
        return status.code == AXIOM_OK ? Convert(db->state->database->Delete(Writes(options), *native, Slice(key))) : status;
    });
}
axiom_status_t axiom_delete_range(axiom_db_t* db, const axiom_writeoptions_t* options,
                                  const axiom_column_family_t* family, axiom_slice_t begin, axiom_slice_t end) {
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        if (!Valid(begin) || !Valid(end)) return Invalid("invalid range");
        const axiom::ColumnFamilyHandle* native;
        status = Family(db->state, family, &native);
        return status.code == AXIOM_OK ? Convert(db->state->database->DeleteRange(Writes(options), *native, Slice(begin), Slice(end))) : status;
    });
}
axiom_status_t axiom_get(axiom_db_t* db, const axiom_readoptions_t* options, const axiom_column_family_t* family,
                         axiom_slice_t key, axiom_buffer_t* out) {
    if (!out) return Invalid("null value output");
    *out = {};
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        if (!Valid(key)) return Invalid("invalid key");
        const axiom::ColumnFamilyHandle* native;
        status = Family(db->state, family, &native);
        if (status.code != AXIOM_OK) return status;
        axiom::ReadOptions read;
        status = Read(db->state, options, &read);
        if (status.code != AXIOM_OK) return status;
        std::vector<uint8_t> value;
        auto result = db->state->database->Get(read, *native, Slice(key), &value);
        return result.ok() ? CopyBuffer({value.data(), value.size()}, out) : Convert(result);
    });
}
axiom_status_t axiom_multiget(axiom_db_t* db, const axiom_readoptions_t* options,
                              const axiom_column_family_t* const* families, const axiom_slice_t* keys,
                              size_t count, axiom_result_t* results) {
    if (count && !results) return Invalid("null MultiGet result array");
    if (count > std::numeric_limits<size_t>::max() / sizeof(axiom_result_t)) return Invalid("MultiGet count overflow");
    for (size_t i = 0; i < count; ++i) results[i] = {};
    const auto setup = Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        if (count && !keys) return Invalid("null MultiGet keys");
        axiom::ReadOptions read;
        status = Read(db->state, options, &read);
        if (status.code != AXIOM_OK) return status;
        std::vector<axiom::Slice> slices(count);
        std::vector<const axiom::ColumnFamilyHandle*> native_families(count);
        std::vector<std::vector<uint8_t>> values(count);
        std::vector<axiom::Status> statuses(count);
        for (size_t i = 0; i < count; ++i) {
            slices[i] = Slice(keys[i]);
            auto family_status = Family(db->state, families ? families[i] : nullptr, &native_families[i]);
            if (family_status.code != AXIOM_OK) results[i].status = family_status;
        }
        auto native = db->state->database->MultiGet(read, native_families.data(), slices.data(), count,
                                                    values.data(), statuses.data());
        if (!native.ok()) return Convert(native);
        for (size_t i = 0; i < count; ++i) {
            if (results[i].status.code != AXIOM_OK) continue;
            results[i].status = Convert(statuses[i]);
            if (statuses[i].ok()) results[i].status = CopyBuffer({values[i].data(), values[i].size()}, &results[i].value);
        }
        return Status();
    });
    if (setup.code != AXIOM_OK) {
        axiom_results_free(results, count);
        for (size_t i = 0; i < count; ++i) results[i].status = setup;
    }
    return setup;
}

axiom_status_t axiom_writebatch_create(axiom_db_t* db, axiom_writebatch_t** out) {
    if (!out) return Invalid("null batch output");
    *out = nullptr;
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        auto batch = std::make_unique<axiom_writebatch_t>();
        batch->state = db->state;
        *out = batch.release();
        return Status();
    });
}
void axiom_writebatch_destroy(axiom_writebatch_t* batch) { Destroy(batch); }
axiom_status_t axiom_writebatch_clear(axiom_writebatch_t* batch) {
    return Guard([&] {
        if (!batch) return Invalid("null batch");
        batch->value.Clear();
        return Status();
    });
}
size_t axiom_writebatch_count(const axiom_writebatch_t* batch) { return batch ? batch->value.Count() : 0; }
axiom_status_t axiom_writebatch_put(axiom_writebatch_t* batch, const axiom_column_family_t* family,
                                    axiom_slice_t key, axiom_slice_t value) {
    return Guard([&] {
        if (!batch || !Valid(key) || !Valid(value)) return Invalid("null batch or invalid bytes");
        const axiom::ColumnFamilyHandle* native;
        auto status = Family(batch->state, family, &native);
        return status.code == AXIOM_OK ? Convert(batch->value.Put(*native, Slice(key), Slice(value))) : status;
    });
}
axiom_status_t axiom_writebatch_delete(axiom_writebatch_t* batch, const axiom_column_family_t* family, axiom_slice_t key) {
    return Guard([&] {
        if (!batch || !Valid(key)) return Invalid("null batch or invalid key");
        const axiom::ColumnFamilyHandle* native;
        auto status = Family(batch->state, family, &native);
        return status.code == AXIOM_OK ? Convert(batch->value.Delete(*native, Slice(key))) : status;
    });
}
axiom_status_t axiom_writebatch_delete_range(axiom_writebatch_t* batch, const axiom_column_family_t* family,
                                             axiom_slice_t begin, axiom_slice_t end) {
    return Guard([&] {
        if (!batch || !Valid(begin) || !Valid(end)) return Invalid("null batch or invalid range");
        const axiom::ColumnFamilyHandle* native;
        auto status = Family(batch->state, family, &native);
        return status.code == AXIOM_OK ? Convert(batch->value.DeleteRange(*native, Slice(begin), Slice(end))) : status;
    });
}
axiom_status_t axiom_write(axiom_db_t* db, const axiom_writeoptions_t* options, const axiom_writebatch_t* batch) {
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        if (!batch || batch->state != db->state) return Invalid("null batch or batch belongs to another database");
        return Convert(db->state->database->Write(Writes(options), batch->value));
    });
}
axiom_status_t axiom_snapshot_create(axiom_db_t* db, axiom_snapshot_t** out) {
    if (!out) return Invalid("null snapshot output");
    *out = nullptr;
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        auto snapshot = std::make_unique<axiom_snapshot_t>();
        snapshot->state = db->state;
        snapshot->value = db->state->database->GetSnapshot();
        *out = snapshot.release();
        return Status();
    });
}

void axiom_snapshot_destroy(axiom_snapshot_t* snapshot) { Destroy(snapshot); }
axiom_status_t axiom_iterator_create(axiom_db_t* db, const axiom_readoptions_t* options,
                                     const axiom_column_family_t* family, axiom_iterator_t** out) {
    if (!out) return Invalid("null iterator output");
    *out = nullptr;
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        const axiom::ColumnFamilyHandle* native;
        status = Family(db->state, family, &native);
        if (status.code != AXIOM_OK) return status;
        axiom::ReadOptions read;
        status = Read(db->state, options, &read);
        if (status.code != AXIOM_OK) return status;
        if (read.iterate_lower_bound && read.iterate_upper_bound &&
            read.iterate_lower_bound->compare(*read.iterate_upper_bound) > 0) return Invalid("iterator bounds are reversed");
        auto iterator = std::make_unique<axiom_iterator_t>();
        iterator->state = db->state;
        iterator->value = db->state->database->NewIterator(read, *native);
        if (!iterator->value) return Status(AXIOM_INCOMPLETE, "native iterator was not created");
        auto native_status = iterator->value->status();
        if (!native_status.ok()) return Convert(native_status);
        *out = iterator.release();
        return Status();
    });
}
void axiom_iterator_destroy(axiom_iterator_t* iterator) { Destroy(iterator); }
axiom_status_t axiom_iterator_seek(axiom_iterator_t* iterator, axiom_slice_t key) {
    return IteratorCall(iterator, [&] {
        auto status = IteratorReady(iterator);
        if (status.code != AXIOM_OK) return status;
        if (!Valid(key)) return Invalid("invalid seek key");
        iterator->value->Seek(Slice(key));
        return Convert(iterator->value->status());
    });
}
axiom_status_t axiom_iterator_seek_for_prev(axiom_iterator_t* iterator, axiom_slice_t key) {
    return IteratorCall(iterator, [&] {
        auto status = IteratorReady(iterator);
        if (status.code != AXIOM_OK) return status;
        if (!Valid(key)) return Invalid("invalid seek key");
        iterator->value->SeekForPrev(Slice(key));
        return Convert(iterator->value->status());
    });
}
#define AXIOM_ITERATOR_POSITION(name, method, require_valid) \
axiom_status_t axiom_iterator_##name(axiom_iterator_t* iterator) { \
    return IteratorCall(iterator, [&] { \
        auto status = IteratorReady(iterator); \
        if (status.code != AXIOM_OK) return status; \
        if (require_valid && !iterator->value->Valid()) { \
            auto native = iterator->value->status(); \
            return native.ok() ? Invalid("iterator is not positioned") : Convert(native); \
        } \
        iterator->value->method(); \
        return Convert(iterator->value->status()); \
    }); \
}
AXIOM_ITERATOR_POSITION(seek_to_first, SeekToFirst, false)
AXIOM_ITERATOR_POSITION(seek_to_last, SeekToLast, false)
AXIOM_ITERATOR_POSITION(next, Next, true)
AXIOM_ITERATOR_POSITION(prev, Prev, true)
#undef AXIOM_ITERATOR_POSITION
int axiom_iterator_valid(const axiom_iterator_t* iterator) {
    if (!iterator) return 0;
    bool valid = false;
    const auto status = Guard([&] {
        auto ready = IteratorReady(iterator);
        if (ready.code != AXIOM_OK) return ready;
        if (iterator->boundary_status.code != AXIOM_OK) return iterator->boundary_status;
        valid = iterator->value->Valid();
        return Status();
    });
    if (status.code != AXIOM_OK) iterator->boundary_status = status;
    return valid;
}
axiom_status_t axiom_iterator_status(const axiom_iterator_t* iterator) {
    return Guard([&] {
        auto status = IteratorReady(iterator);
        if (status.code != AXIOM_OK) return status;
        if (iterator->boundary_status.code != AXIOM_OK) return iterator->boundary_status;
        return Convert(iterator->value->status());
    });
}
axiom_status_t axiom_iterator_key(const axiom_iterator_t* iterator, axiom_slice_t* out) {
    if (!out) return Invalid("null key output");
    *out = {};
    return Guard([&] {
        auto status = IteratorReady(iterator);
        if (status.code != AXIOM_OK) return status;
        if (iterator->boundary_status.code != AXIOM_OK) return iterator->boundary_status;
        if (!iterator->value->Valid()) {
            auto native = iterator->value->status();
            return native.ok() ? Invalid("iterator is not positioned") : Convert(native);
        }
        *out = Borrow(iterator->value->key());
        return Status();
    });
}
axiom_status_t axiom_iterator_value(const axiom_iterator_t* iterator, axiom_slice_t* out) {
    if (!out) return Invalid("null value output");
    *out = {};
    return Guard([&] {
        auto status = IteratorReady(iterator);
        if (status.code != AXIOM_OK) return status;
        if (iterator->boundary_status.code != AXIOM_OK) return iterator->boundary_status;
        if (!iterator->value->Valid()) {
            auto native = iterator->value->status();
            return native.ok() ? Invalid("iterator is not positioned") : Convert(native);
        }
        *out = Borrow(iterator->value->value());
        return Status();
    });
}
axiom_status_t axiom_flush(axiom_db_t* db) {
    return Guard([&] {
        auto status = Ready(db);
        return status.code == AXIOM_OK ? Convert(db->state->database->Flush()) : status;
    });
}
axiom_status_t axiom_get_int_property(axiom_db_t* db, axiom_slice_t name, uint64_t* out) {
    if (out) *out = 0;
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        if (!out || !Valid(name)) return Invalid("invalid property name or output");
        return db->state->database->GetIntProperty(Slice(name), out) ? Status() : Status(AXIOM_NOT_FOUND, "unknown integer property");
    });
}
axiom_status_t axiom_get_property(axiom_db_t* db, axiom_slice_t name, axiom_buffer_t* out) {
    if (!out) return Invalid("null property output");
    *out = {};
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        if (!Valid(name)) return Invalid("invalid property name");
        std::string value;
        if (!db->state->database->GetProperty(Slice(name), &value)) return Status(AXIOM_NOT_FOUND, "unknown string property");
        return CopyBuffer(axiom::Slice(value), out);
    });
}

axiom_status_t axiom_transactionoptions_create(axiom_transactionoptions_t** out) { return Create(out); }
void axiom_transactionoptions_destroy(axiom_transactionoptions_t* options) { Destroy(options); }
axiom_status_t axiom_transactionoptions_set_mode(axiom_transactionoptions_t* options, uint32_t mode) {
    if (!options || mode > AXIOM_TRANSACTION_PESSIMISTIC) return Invalid("invalid transaction mode");
    options->value.mode = mode == AXIOM_TRANSACTION_PESSIMISTIC ?
        axiom::TransactionOptions::Mode::kPessimistic : axiom::TransactionOptions::Mode::kOptimistic;
    return Status();
}
axiom_status_t axiom_transactionoptions_set_lock_timeout_ms(axiom_transactionoptions_t* options, int64_t value) {
    if (!options || value < 0) return Invalid("invalid transaction lock timeout");
    options->value.lock_timeout_ms = value; return Status();
}
axiom_status_t axiom_transactionoptions_set_serializable(axiom_transactionoptions_t* options, int value) {
    if (!options) return Invalid("null transaction options");
    options->value.serializable = value != 0; return Status();
}
axiom_status_t axiom_transaction_begin(axiom_db_t* db, const axiom_writeoptions_t* writes,
                                       const axiom_transactionoptions_t* options, axiom_transaction_t** out) {
    if (!out) return Invalid("null transaction output");
    *out = nullptr;
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        auto transaction = std::make_unique<axiom_transaction_t>();
        transaction->state = db->state;
        auto native = db->state->database->BeginTransaction(Writes(writes),
            options ? options->value : axiom::TransactionOptions{}, &transaction->value);
        if (!native.ok()) return Convert(native);
        *out = transaction.release(); return Status();
    });
}
void axiom_transaction_destroy(axiom_transaction_t* transaction) { Destroy(transaction); }
#define AXIOM_TRANSACTION_WRITE(name, method) \
axiom_status_t axiom_transaction_##name(axiom_transaction_t* transaction, const axiom_column_family_t* family, \
                                       axiom_slice_t key, axiom_slice_t value) { \
    return Guard([&] { \
        if (!Valid(key) || !Valid(value)) return Invalid("invalid transaction bytes"); \
        const axiom::ColumnFamilyHandle* native; \
        auto status = TransactionFamily(transaction, family, &native); \
        return status.code == AXIOM_OK ? Convert(transaction->value->method(*native, Slice(key), Slice(value))) : status; \
    }); \
}
AXIOM_TRANSACTION_WRITE(put, Put)
AXIOM_TRANSACTION_WRITE(insert, Insert)
AXIOM_TRANSACTION_WRITE(merge, Merge)
#undef AXIOM_TRANSACTION_WRITE
axiom_status_t axiom_transaction_delete(axiom_transaction_t* transaction, const axiom_column_family_t* family, axiom_slice_t key) {
    return Guard([&] {
        if (!Valid(key)) return Invalid("invalid transaction key");
        const axiom::ColumnFamilyHandle* native;
        auto status = TransactionFamily(transaction, family, &native);
        return status.code == AXIOM_OK ? Convert(transaction->value->Delete(*native, Slice(key))) : status;
    });
}
axiom_status_t axiom_transaction_get(axiom_transaction_t* transaction, const axiom_column_family_t* family,
                                     axiom_slice_t key, axiom_buffer_t* out) {
    return TransactionRead(transaction, family, key, out, false);
}
axiom_status_t axiom_transaction_get_for_update(axiom_transaction_t* transaction, const axiom_column_family_t* family,
                                                axiom_slice_t key, axiom_buffer_t* out) {
    return TransactionRead(transaction, family, key, out, true);
}
axiom_status_t axiom_transaction_multiget(axiom_transaction_t* transaction, const axiom_column_family_t* const* families,
                                          const axiom_slice_t* keys, size_t count, axiom_result_t* results) {
    return TransactionReadMany(transaction, families, keys, count, results, false);
}
axiom_status_t axiom_transaction_multiget_for_update(axiom_transaction_t* transaction, const axiom_column_family_t* const* families,
                                                     const axiom_slice_t* keys, size_t count, axiom_result_t* results) {
    return TransactionReadMany(transaction, families, keys, count, results, true);
}
axiom_status_t axiom_transaction_track_for_update(axiom_transaction_t* transaction, const axiom_column_family_t* family,
                                                  const axiom_slice_t* keys, size_t count) {
    return Guard([&] {
        const axiom::ColumnFamilyHandle* native;
        auto status = TransactionFamily(transaction, family, &native);
        if (status.code != AXIOM_OK) return status;
        if (count && !keys) return Invalid("null tracking keys");
        std::vector<axiom::Slice> slices; slices.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            if (!Valid(keys[i])) return Invalid("invalid tracking key");
            slices.push_back(Slice(keys[i]));
        }
        return Convert(transaction->value->TrackForUpdate(*native, slices.data(), count));
    });
}
axiom_status_t axiom_transaction_put_untracked(axiom_transaction_t* transaction, const axiom_column_family_t* family,
                                               const axiom_slice_t* keys, const axiom_slice_t* values, size_t count) {
    return Guard([&] {
        const axiom::ColumnFamilyHandle* native;
        auto status = TransactionFamily(transaction, family, &native);
        if (status.code != AXIOM_OK) return status;
        if (count && (!keys || !values)) return Invalid("null untracked keys/values");
        std::vector<axiom::Slice> native_keys, native_values;
        native_keys.reserve(count); native_values.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            if (!Valid(keys[i]) || !Valid(values[i])) return Invalid("invalid untracked bytes");
            native_keys.push_back(Slice(keys[i])); native_values.push_back(Slice(values[i]));
        }
        return Convert(transaction->value->PutUntracked(*native, native_keys.data(), native_values.data(), count));
    });
}
axiom_status_t axiom_transaction_iterator_create(axiom_transaction_t* transaction, const axiom_readoptions_t* options,
                                                 const axiom_column_family_t* family, axiom_iterator_t** out) {
    if (!out) return Invalid("null transaction iterator output");
    *out = nullptr;
    return Guard([&] {
        const axiom::ColumnFamilyHandle* native;
        auto status = TransactionFamily(transaction, family, &native);
        if (status.code != AXIOM_OK) return status;
        axiom::ReadOptions read;
        status = Read(transaction->state, options, &read);
        if (status.code != AXIOM_OK) return status;
        if (read.iterate_lower_bound && read.iterate_upper_bound &&
            read.iterate_lower_bound->compare(*read.iterate_upper_bound) > 0) return Invalid("iterator bounds are reversed");
        auto iterator = std::make_unique<axiom_iterator_t>();
        iterator->state = transaction->state;
        iterator->value = transaction->value->NewIterator(read, *native);
        if (!iterator->value) return Status(AXIOM_INCOMPLETE, "native iterator was not created");
        auto result = iterator->value->status();
        if (!result.ok()) return Convert(result);
        *out = iterator.release(); return Status();
    });
}
axiom_status_t axiom_transaction_require_empty_range(axiom_transaction_t* transaction, const axiom_column_family_t* family,
                                                     axiom_slice_t lower, axiom_slice_t upper) {
    return Guard([&] {
        if (!Valid(lower) || !Valid(upper)) return Invalid("invalid empty range bounds");
        const axiom::ColumnFamilyHandle* native;
        auto status = TransactionFamily(transaction, family, &native);
        return status.code == AXIOM_OK ? Convert(transaction->value->RequireEmptyRange(*native, Slice(lower), Slice(upper))) : status;
    });
}
axiom_status_t axiom_transaction_require_empty_range_unless_put(axiom_transaction_t* transaction, const axiom_column_family_t* family,
                                                                axiom_slice_t lower, axiom_slice_t upper, axiom_slice_t restored_key) {
    return Guard([&] {
        if (!Valid(lower) || !Valid(upper) || !Valid(restored_key)) return Invalid("invalid empty range bytes");
        const axiom::ColumnFamilyHandle* native;
        auto status = TransactionFamily(transaction, family, &native);
        return status.code == AXIOM_OK ? Convert(transaction->value->RequireEmptyRangeUnlessPut(*native, Slice(lower), Slice(upper), Slice(restored_key))) : status;
    });
}
#define AXIOM_TRANSACTION_CONTROL(name, method) \
axiom_status_t axiom_transaction_##name(axiom_transaction_t* transaction) { \
    return Guard([&] { \
        if (!transaction) return Invalid("null transaction"); \
        auto status = Ready(transaction->state); \
        return status.code == AXIOM_OK ? Convert(transaction->value->method()) : status; \
    }); \
}
AXIOM_TRANSACTION_CONTROL(set_savepoint, SetSavePoint)
AXIOM_TRANSACTION_CONTROL(rollback_to_savepoint, RollbackToSavePoint)
AXIOM_TRANSACTION_CONTROL(commit, Commit)
#undef AXIOM_TRANSACTION_CONTROL
axiom_status_t axiom_transaction_rollback(axiom_transaction_t* transaction) {
    return Guard([&] { return transaction ? Convert(transaction->value->Rollback()) : Invalid("null transaction"); });
}
axiom_status_t axiom_merge(axiom_db_t* db, const axiom_writeoptions_t* options, const axiom_column_family_t* family,
                           axiom_slice_t key, axiom_slice_t operand) {
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        if (!Valid(key) || !Valid(operand)) return Invalid("invalid merge bytes");
        const axiom::ColumnFamilyHandle* native;
        status = Family(db->state, family, &native);
        return status.code == AXIOM_OK ? Convert(db->state->database->Merge(Writes(options), *native, Slice(key), Slice(operand))) : status;
    });
}
axiom_status_t axiom_writebatch_merge(axiom_writebatch_t* batch, const axiom_column_family_t* family,
                                      axiom_slice_t key, axiom_slice_t operand) {
    return Guard([&] {
        if (!batch || !Valid(key) || !Valid(operand)) return Invalid("null batch or invalid merge bytes");
        const axiom::ColumnFamilyHandle* native;
        auto status = Family(batch->state, family, &native);
        return status.code == AXIOM_OK ? Convert(batch->value.Merge(*native, Slice(key), Slice(operand))) : status;
    });
}
axiom_status_t axiom_get_with_sequence(axiom_db_t* db, const axiom_readoptions_t* options, const axiom_column_family_t* family,
                                       axiom_slice_t key, axiom_buffer_t* out, uint64_t* sequence) {
    if (out) *out = {};
    if (sequence) *sequence = UINT64_MAX;
    return Guard([&] {
        auto status = Ready(db);
        if (status.code != AXIOM_OK) return status;
        if (!out || !sequence || !Valid(key)) return Invalid("invalid GetWithSeq output/key");
        const axiom::ColumnFamilyHandle* native;
        status = Family(db->state, family, &native);
        if (status.code != AXIOM_OK) return status;
        axiom::ReadOptions read;
        status = Read(db->state, options, &read);
        if (status.code != AXIOM_OK) return status;
        std::vector<uint8_t> value; uint64_t found = UINT64_MAX;
        const auto result = db->state->database->GetWithSeq(read, *native, Slice(key), &value, &found);
        if (!result.ok()) return Convert(result);
        status = CopyBuffer({value.data(), value.size()}, out);
        if (status.code == AXIOM_OK) *sequence = found;
        return status;
    });
}

axiom_status_t axiom_begin_shutdown(axiom_db_t* db) {
    if (!db || !db->state || !db->state->database) return Invalid("null database");
    unsigned expected = 0;
    db->state->lifecycle.compare_exchange_strong(expected, 1, std::memory_order_acq_rel);
    if (expected != 2) db->state->database->BeginShutdown();
    return expected == 2 ? Status(AXIOM_SHUTDOWN_IN_PROGRESS, "database has been closed") : Status();
}
axiom_status_t axiom_sync_wal(axiom_db_t* db) {
    return Guard([&] { auto status = Ready(db); return status.code == AXIOM_OK ? Convert(db->state->database->SyncWAL()) : status; });
}
axiom_status_t axiom_resume(axiom_db_t* db) {
    return Guard([&] { auto status = Ready(db); return status.code == AXIOM_OK ? Convert(db->state->database->Resume()) : status; });
}
axiom_status_t axiom_checkpoint_create(axiom_db_t* db, const char* directory, axiom_checkpoint_info_t* out) {
    if (out) *out = {};
    return Guard([&] {
        auto status = Ready(db); if (status.code != AXIOM_OK) return status;
        if (!directory) return Invalid("null checkpoint directory");
        axiom::CheckpointInfo info;
        auto native = db->state->database->CreateCheckpoint(directory, &info);
        if (native.ok() && out) *out = {info.files, info.linked_files, info.copied_bytes};
        return Convert(native);
    });
}
axiom_status_t axiom_checkpoint_verify(const char* directory) {
    return Guard([&] { return directory ? Convert(axiom::Checkpoint::Verify(directory)) : Invalid("null checkpoint directory"); });
}
axiom_status_t axiom_backup_engine_open(const char* directory, axiom_backup_engine_t** out) {
    if (!out) return Invalid("null backup engine output");
    *out = nullptr;
    return Guard([&] {
        if (!directory) return Invalid("null backup repository");
        auto handle = std::make_unique<axiom_backup_engine_t>();
        auto native = axiom::BackupEngine::Open(directory, &handle->value);
        if (!native.ok()) return Convert(native);
        *out = handle.release(); return Status();
    });
}
void axiom_backup_engine_destroy(axiom_backup_engine_t* handle) { Destroy(handle); }
axiom_status_t axiom_backup_create(axiom_backup_engine_t* handle, axiom_db_t* db, axiom_backup_create_info_t* out) {
    if (out) *out = {};
    return Guard([&] {
        if (!handle) return Invalid("null backup engine");
        auto status = Ready(db); if (status.code != AXIOM_OK) return status;
        axiom::BackupCreateInfo info; auto native = handle->value->CreateNewBackup(*db->state->database, &info);
        if (native.ok() && out) *out = {BackupInfo(info.backup), info.copied_bytes, info.reused_files, info.reused_bytes};
        return Convert(native);
    });
}
axiom_status_t axiom_backup_list(const axiom_backup_engine_t* handle, axiom_backup_infos_t** out) {
    if (!out) return Invalid("null backup list output");
    *out = nullptr;
    return Guard([&] {
        if (!handle) return Invalid("null backup engine");
        auto result = std::make_unique<axiom_backup_infos_t>(); auto status = handle->value->GetBackupInfo(&result->value);
        if (!status.ok()) return Convert(status);
        *out = result.release(); return Status();
    });
}
void axiom_backup_infos_destroy(axiom_backup_infos_t* infos) { Destroy(infos); }
size_t axiom_backup_infos_count(const axiom_backup_infos_t* infos) { return infos ? infos->value.size() : 0; }
axiom_status_t axiom_backup_infos_at(const axiom_backup_infos_t* infos, size_t index, axiom_backup_info_t* out) {
    if (!out) return Invalid("null backup info output");
    *out = {};
    if (!infos || index >= infos->value.size()) return Invalid("backup info index out of bounds");
    *out = BackupInfo(infos->value[index]); return Status();
}
axiom_status_t axiom_backup_verify(const axiom_backup_engine_t* handle, uint64_t id) {
    return Guard([&] { return handle ? Convert(handle->value->VerifyBackup(id)) : Invalid("null backup engine"); });
}
axiom_status_t axiom_backup_restore(const axiom_backup_engine_t* handle, uint64_t id, const char* directory) {
    return Guard([&] { return handle && directory ? Convert(handle->value->RestoreDBFromBackup(id, directory)) : Invalid("null backup engine or restore directory"); });
}
axiom_status_t axiom_backup_delete(axiom_backup_engine_t* handle, uint64_t id) {
    return Guard([&] { return handle ? Convert(handle->value->DeleteBackup(id)) : Invalid("null backup engine"); });
}
axiom_status_t axiom_backup_garbage_collect(axiom_backup_engine_t* handle) {
    return Guard([&] { return handle ? Convert(handle->value->GarbageCollect()) : Invalid("null backup engine"); });
}
axiom_status_t axiom_ingestoptions_create(axiom_ingestoptions_t** out) { return Create(out); }
void axiom_ingestoptions_destroy(axiom_ingestoptions_t* options) { Destroy(options); }
axiom_status_t axiom_ingestoptions_set_lock_timeout_ms(axiom_ingestoptions_t* options, int64_t timeout) {
    if (!options || timeout < 0) return Invalid("null ingest options or negative timeout");
    options->value.lock_timeout_ms = timeout; return Status();
}
axiom_status_t axiom_ingestoptions_set_no_wait(axiom_ingestoptions_t* options, int no_wait) {
    if (!options) return Invalid("null ingest options");
    options->value.no_wait = no_wait != 0;
    return Status();
}
axiom_status_t axiom_ingest_external_file(axiom_db_t* db, const axiom_column_family_t* family,
                                         const char* directory, const axiom_ingestoptions_t* options) {
    return Guard([&] {
        if (!db || !directory) return Invalid("null database or external file directory");
        const axiom::ColumnFamilyHandle* native;
        auto status = Family(db->state, family, &native); if (status.code != AXIOM_OK) return status;
        return Convert(db->state->database->IngestExternalFile(*native, directory, options ? options->value : axiom::IngestOptions{}));
    });
}
axiom_status_t axiom_exportoptions_create(axiom_exportoptions_t** out) { return Create(out); }
void axiom_exportoptions_destroy(axiom_exportoptions_t* options) { Destroy(options); }
axiom_status_t axiom_exportoptions_set_snapshot(axiom_exportoptions_t* options, const axiom_snapshot_t* snapshot) {
    return Guard([&] {
        if (!options) return Invalid("null export options");
        if (snapshot) { auto status = Ready(snapshot->state); if (status.code != AXIOM_OK) return status; }
        options->snapshot_state = snapshot ? snapshot->state : nullptr;
        options->value.snapshot = snapshot ? snapshot->value : axiom::Snapshot{}; return Status();
    });
}
axiom_status_t axiom_exportoptions_set_destination_family_id(axiom_exportoptions_t* options, const uint32_t* id) {
    if (!options) return Invalid("null export options");
    options->value.destination_family_id = id ? std::optional<uint32_t>(*id) : std::nullopt; return Status();
}
axiom_status_t axiom_export_range(axiom_db_t* db, const axiom_column_family_t* family, axiom_slice_t begin,
                                 axiom_slice_t end, const char* directory, const axiom_exportoptions_t* options,
                                 axiom_external_file_info_t* out) {
    if (out) *out = {};
    return Guard([&] {
        if (!db || !directory || !Valid(begin) || !Valid(end)) return Invalid("invalid export argument");
        const axiom::ColumnFamilyHandle* native;
        auto status = Family(db->state, family, &native); if (status.code != AXIOM_OK) return status;
        if (options && options->snapshot_state && options->snapshot_state != db->state) return Invalid("snapshot belongs to another database");
        axiom::ExternalFileInfo info;
        auto result = db->state->database->ExportRange(*native, Slice(begin), Slice(end), directory,
            options ? options->value : axiom::ExportRangeOptions{}, &info);
        if (result.ok() && out) *out = ExternalInfo(info);
        return Convert(result);
    });
}
axiom_status_t axiom_get_approximate_size(axiom_db_t* db, const axiom_column_family_t* family,
                                         axiom_slice_t begin, axiom_slice_t end, uint64_t* bytes) {
    if (!bytes) return Invalid("null size output");
    *bytes = 0;
    return Guard([&] {
        if (!db || !Valid(begin) || !Valid(end)) return Invalid("invalid approximate size argument");
        const axiom::ColumnFamilyHandle* native;
        auto status = Family(db->state, family, &native); if (status.code != AXIOM_OK) return status;
        uint64_t result = 0;
        auto s = db->state->database->GetApproximateSize(*native, Slice(begin), Slice(end), &result);
        if (s.ok()) *bytes = result;
        return Convert(s);
    });
}
axiom_status_t axiom_compact_range(axiom_db_t* db, const axiom_column_family_t* family,
                                  const axiom_slice_t* begin, const axiom_slice_t* end) {
    return Guard([&] {
        if (!db || (begin && !Valid(*begin)) || (end && !Valid(*end))) return Invalid("invalid compaction argument");
        const axiom::ColumnFamilyHandle* native;
        auto status = Family(db->state, family, &native); if (status.code != AXIOM_OK) return status;
        return Convert(db->state->database->CompactRange(*native,
            begin ? std::optional<axiom::Slice>(Slice(*begin)) : std::nullopt,
            end ? std::optional<axiom::Slice>(Slice(*end)) : std::nullopt));
    });
}
axiom_status_t axiom_sstoptions_create(axiom_sstoptions_t** out) { return Create(out); }
void axiom_sstoptions_destroy(axiom_sstoptions_t* options) { Destroy(options); }
#define SST_SETTER(name, type, member) \
axiom_status_t name(axiom_sstoptions_t* options, type value) { \
    if (!options) return Invalid("null SST options"); \
    options->value.member = value; \
    return Status(); \
}
SST_SETTER(axiom_sstoptions_set_column_family_id, uint32_t, column_family_id)
SST_SETTER(axiom_sstoptions_set_ttl_seconds, uint64_t, ttl_seconds)
SST_SETTER(axiom_sstoptions_set_range_tombstone_byte_limit, size_t, range_tombstone_byte_limit)
#undef SST_SETTER
axiom_status_t axiom_sstoptions_set_clock(axiom_sstoptions_t* options, const axiom_clock_t* clock) {
    if (!options) return Invalid("null SST options");
    options->value.clock = clock ? clock->value : nullptr;
    return Status();
}
axiom_status_t axiom_sst_write(const axiom_sstoptions_t* options, const char* directory,
                              axiom_sst_source_t source, axiom_external_file_info_t* out) {
    if (out) *out = {};
    return Guard([&] {
        if (!directory || !source.next) return Invalid("null SST directory or source");
        axiom::ExternalFileInfo info;
        auto result = axiom::SstFileWriter::Write(options ? options->value : axiom::SstFileOptions{}, directory, Source(source), &info);
        if (result.ok() && out) *out = ExternalInfo(info);
        return Convert(result);
    });
}
axiom_status_t axiom_sst_write_parallel(const axiom_sstoptions_t* options, const char* directory,
                                       const axiom_sst_source_t* sources, size_t count, axiom_external_file_info_t* out) {
    if (out) *out = {};
    return Guard([&] {
        if (!directory || (count && !sources)) return Invalid("null SST directory or sources");
        std::vector<axiom::SstFileWriter::Source> native;
        native.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            if (!sources[i].next) return Invalid("null SST source callback");
            native.push_back(Source(sources[i]));
        }
        axiom::ExternalFileInfo info;
        auto result = axiom::SstFileWriter::WriteParallel(options ? options->value : axiom::SstFileOptions{}, directory, native, &info);
        if (result.ok() && out) *out = ExternalInfo(info);
        return Convert(result);
    });
}
axiom_status_t axiom_merge_operator_create(const char* name, void* context, axiom_callback_destroy_fn destroy,
    axiom_partial_merge_fn partial, axiom_full_merge_fn full, axiom_merge_operator_t** out) {
    if (!out) return Invalid("null merge operator output");
    *out = nullptr;
    if (!name || !*name || !partial || !full) return Invalid("invalid merge operator callbacks or name");
    return CreateCallback<axiom_merge_operator_t, MergeAdapter>(out, context, destroy, name, partial, full);
}
void axiom_merge_operator_destroy(axiom_merge_operator_t* handle) { Destroy(handle); }
axiom_status_t axiom_compaction_filter_create(const char* name, void* context, axiom_callback_destroy_fn destroy,
    axiom_filter_fn filter, axiom_compaction_filter_t** out) {
    if (!out) return Invalid("null compaction filter output");
    *out = nullptr;
    if (!name || !*name || !filter) return Invalid("invalid compaction filter callback or name");
    return CreateCallback<axiom_compaction_filter_t, FilterAdapter>(out, context, destroy, name, filter);
}
void axiom_compaction_filter_destroy(axiom_compaction_filter_t* handle) { Destroy(handle); }
axiom_status_t axiom_clock_create(void* context, axiom_callback_destroy_fn destroy, axiom_clock_now_fn now, axiom_clock_t** out) {
    if (!out) return Invalid("null clock output");
    *out = nullptr;
    if (!now) return Invalid("null clock callback");
    return CreateCallback<axiom_clock_t, ClockAdapter>(out, context, destroy, now);
}
void axiom_clock_destroy(axiom_clock_t* handle) { Destroy(handle); }
axiom_status_t axiom_options_set_merge_operator(axiom_options_t* options, axiom_slice_t family, const axiom_merge_operator_t* callback) {
    return Guard([&] {
        if (!options || !Valid(family)) return Invalid("invalid options or family name");
        auto name = String(family);
        if (callback) options->value.merge_operators[name] = callback->value; else options->value.merge_operators.erase(name);
        return Status();
    });
}
axiom_status_t axiom_options_set_compaction_filter(axiom_options_t* options, axiom_slice_t family, const axiom_compaction_filter_t* callback) {
    return Guard([&] {
        if (!options || !Valid(family)) return Invalid("invalid options or family name");
        auto name = String(family);
        if (callback) options->value.compaction_filters[name] = callback->value; else options->value.compaction_filters.erase(name);
        return Status();
    });
}
axiom_status_t axiom_options_set_clock(axiom_options_t* options, const axiom_clock_t* clock) {
    if (!options) return Invalid("null options");
    options->value.clock = clock ? clock->value : nullptr;
    return Status();
}
axiom_status_t axiom_column_family_options_create(axiom_column_family_options_t** out) { return Create(out); }
void axiom_column_family_options_destroy(axiom_column_family_options_t* options) { Destroy(options); }
axiom_status_t axiom_column_family_options_set_merge_operator(axiom_column_family_options_t* options, const axiom_merge_operator_t* callback) {
    if (!options) return Invalid("null column family options");
    options->value.merge_operator = callback ? callback->value : nullptr;
    return Status();
}
axiom_status_t axiom_column_family_options_set_compaction_filter(axiom_column_family_options_t* options, const axiom_compaction_filter_t* callback) {
    if (!options) return Invalid("null column family options");
    options->value.compaction_filter = callback ? callback->value : nullptr;
    return Status();
}
axiom_status_t axiom_column_family_options_set_ttl_seconds(axiom_column_family_options_t* options, uint64_t seconds) {
    if (!options) return Invalid("null column family options");
    options->value.ttl_seconds = seconds;
    return Status();
}
axiom_status_t axiom_column_family_create_with_options(axiom_db_t* db, axiom_slice_t name,
    const axiom_column_family_options_t* options, axiom_column_family_t** out) {
    if (!out) return Invalid("null column family output");
    *out = nullptr;
    return Guard([&] {
        auto status = Ready(db); if (status.code != AXIOM_OK) return status;
        if (!Valid(name)) return Invalid("invalid column family name");
        auto handle = std::make_unique<axiom_column_family_t>(); handle->state = db->state;
        auto native = db->state->database->CreateColumnFamily(Slice(name), options ? options->value : axiom::ColumnFamilyOptions{}, &handle->value);
        if (!native.ok()) return Convert(native);
        *out = handle.release(); return Status();
    });
}

axiom_status_t axiom_column_family_ensure(axiom_db_t* db, axiom_slice_t name,
    const axiom_column_family_options_t* options, uint32_t expected_id, axiom_column_family_t** out) {
    if (!out) return Invalid("null column family output");
    *out = nullptr;
    return Guard([&] {
        auto status = Ready(db); if (status.code != AXIOM_OK) return status;
        if (!Valid(name)) return Invalid("invalid column family name");
        auto handle = std::make_unique<axiom_column_family_t>(); handle->state = db->state;
        const auto native = db->state->database->EnsureColumnFamily(Slice(name),
            options ? options->value : axiom::ColumnFamilyOptions{}, expected_id, &handle->value);
        if (!native.ok()) return Convert(native);
        *out = handle.release(); return Status();
    });
}
axiom_status_t axiom_column_family_ensure_dropped(axiom_db_t* db, axiom_slice_t name, uint32_t expected_id) {
    return Guard([&] {
        const auto status = Ready(db); if (status.code != AXIOM_OK) return status;
        if (!Valid(name)) return Invalid("invalid column family name");
        return Convert(db->state->database->EnsureColumnFamilyDropped(Slice(name), expected_id));
    });
}

size_t axiom_writebatch_byte_size(const axiom_writebatch_t* batch) { return batch ? batch->value.ByteSize() : 0; }
axiom_status_t axiom_writebatch_data(const axiom_writebatch_t* batch, axiom_slice_t* out) {
    if (!out) return Invalid("null batch data output");
    *out = {};
    if (!batch) return Invalid("null batch");
    *out = Borrow(batch->value.Data()); return Status();
}
axiom_status_t axiom_writebatch_set_contents(axiom_writebatch_t* batch, axiom_slice_t encoded) {
    return Guard([&] { return batch && Valid(encoded) ? Convert(batch->value.SetContents(Slice(encoded))) : Invalid("null batch or invalid encoding bytes"); });
}
axiom_status_t axiom_writebatch_iterate(const axiom_writebatch_t* batch, axiom_batch_visit_fn callback, void* context) {
    return Guard([&] {
        if (!batch || !callback) return Invalid("null batch or visitor");
        struct Visitor final : axiom::WriteBatch::Handler {
            axiom_batch_visit_fn callback_; void* context_;
            Visitor(axiom_batch_visit_fn cb, void* opaque) : callback_(cb), context_(opaque) {}
            axiom::Status Record(axiom::WriteBatch::Type type, uint32_t family, axiom::Slice key, axiom::Slice value) override {
                return NativeGuard([&] { return callback_(context_, static_cast<uint32_t>(type), family, Borrow(key), Borrow(value)); });
            }
        } visitor(callback, context);
        return Convert(batch->value.Iterate(visitor));
    });
}
axiom_status_t axiom_snapshot_read_before(const axiom_snapshot_t* snapshot, uint64_t* out) {
    if (!out) return Invalid("null snapshot sequence output");
    *out = 0; if (!snapshot) return Invalid("null snapshot");
    *out = snapshot->value.read_before(); return Status();
}
axiom_status_t axiom_snapshot_read_time_micros(const axiom_snapshot_t* snapshot, uint64_t* out) {
    if (!out) return Invalid("null snapshot time output");
    *out = 0; if (!snapshot) return Invalid("null snapshot");
    *out = snapshot->value.read_time_micros(); return Status();
}
axiom_status_t axiom_statistics_collect(axiom_db_t* db, axiom_statistics_t** out) {
    if (!out) return Invalid("null statistics output");
    *out = nullptr;
    return Guard([&] {
        auto status = Ready(db); if (status.code != AXIOM_OK) return status;
        auto result = std::make_unique<axiom_statistics_t>();
        auto native = axiom::CollectStatistics(*db->state->database, &result->value);
        if (!native.ok()) return Convert(native);
        *out = result.release(); return Status();
    });
}
void axiom_statistics_destroy(axiom_statistics_t* statistics) { Destroy(statistics); }
axiom_status_t axiom_statistics_format_prometheus(const axiom_statistics_t* statistics, axiom_slice_t instance, axiom_buffer_t* out) {
    if (!out) return Invalid("null statistics text output");
    *out = {};
    return Guard([&] {
        if (!statistics || !Valid(instance)) return Invalid("null statistics or invalid instance bytes");
        std::string text;
        auto native = axiom::FormatPrometheus(statistics->value, &text,
            std::string_view(instance.size ? static_cast<const char*>(instance.data) : "", instance.size));
        return native.ok() ? CopyBuffer(axiom::Slice(text), out) : Convert(native);
    });
}

axiom_status_t axiom_logger_create(uint32_t level, void* context, axiom_callback_destroy_fn destroy,
    axiom_logger_write_fn write, axiom_logger_flush_fn flush, axiom_logger_t** out) {
    if (!out) return Invalid("null logger output");
    *out = nullptr;
    if (level > AXIOM_LOG_TRACE || !write) return Invalid("invalid logger level or callback");
    return CreateCallback<axiom_logger_t, LoggerAdapter>(out, context, destroy, static_cast<axiom::LogLevel>(level), write, flush);
}
axiom_status_t axiom_logger_create_stderr(uint32_t level, axiom_logger_t** out) {
    if (!out) return Invalid("null logger output");
    *out = nullptr;
    return Guard([&] {
        if (level > AXIOM_LOG_TRACE) return Invalid("invalid logger level");
        auto result = std::make_unique<axiom_logger_t>();
        auto status = axiom::CreateStderrLogger(static_cast<axiom::LogLevel>(level), &result->value);
        if (!status.ok()) return Convert(status);
        *out = result.release(); return Status();
    });
}
axiom_status_t axiom_logger_create_rotating_file(const char* path, uint64_t bytes, uint32_t files,
    uint32_t level, axiom_logger_t** out) {
    if (!out) return Invalid("null logger output");
    *out = nullptr;
    return Guard([&] {
        if (!path || level > AXIOM_LOG_TRACE) return Invalid("invalid logger path or level");
        auto result = std::make_unique<axiom_logger_t>();
        axiom::FileLoggerOptions options{path, bytes, files, static_cast<axiom::LogLevel>(level)};
        auto status = axiom::CreateRotatingFileLogger(options, &result->value);
        if (!status.ok()) return Convert(status);
        *out = result.release(); return Status();
    });
}
void axiom_logger_destroy(axiom_logger_t* logger) { Destroy(logger); }
const char* axiom_log_level_name(uint32_t level) {
    return level <= AXIOM_LOG_TRACE ? axiom::LogLevelName(static_cast<axiom::LogLevel>(level)) : "UNKNOWN";
}
int axiom_logger_enabled(const axiom_logger_t* logger, uint32_t level) {
    return logger && level <= AXIOM_LOG_TRACE && logger->value->Enabled(static_cast<axiom::LogLevel>(level));
}
axiom_status_t axiom_logger_maximum_level(const axiom_logger_t* logger, uint32_t* out) {
    if (!out) return Invalid("null logger level output");
    *out = 0; if (!logger) return Invalid("null logger");
    *out = static_cast<uint32_t>(logger->value->maximum_level()); return Status();
}
axiom_status_t axiom_logger_set_maximum_level(axiom_logger_t* logger, uint32_t level) {
    if (!logger || level > AXIOM_LOG_TRACE) return Invalid("invalid logger or level");
    return Convert(logger->value->SetMaximumLevel(static_cast<axiom::LogLevel>(level)));
}
axiom_status_t axiom_logger_failure_count(const axiom_logger_t* logger, uint64_t* out) {
    if (!out) return Invalid("null logger failure count output");
    *out = 0; if (!logger) return Invalid("null logger");
    *out = logger->value->failure_count(); return Status();
}
axiom_status_t axiom_logger_log(axiom_logger_t* logger, uint32_t level, axiom_slice_t component, axiom_slice_t message) {
    return Guard([&] {
        if (!logger || level > AXIOM_LOG_TRACE || !Valid(component) || !Valid(message)) return Invalid("invalid logger or record");
        return Convert(logger->value->Log(static_cast<axiom::LogLevel>(level),
            std::string_view(component.size ? static_cast<const char*>(component.data) : "", component.size),
            std::string_view(message.size ? static_cast<const char*>(message.data) : "", message.size)));
    });
}
axiom_status_t axiom_logger_flush(axiom_logger_t* logger) {
    return Guard([&] { return logger ? Convert(logger->value->Flush()) : Invalid("null logger"); });
}
axiom_status_t axiom_options_set_logger(axiom_options_t* options, const axiom_logger_t* logger) {
    if (!options) return Invalid("null options");
    options->value.logger = logger ? logger->value : nullptr; return Status();
}

} // extern "C"
