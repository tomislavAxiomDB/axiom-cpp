#include "axiom/db.h"
#include "column_family_registry.h"
#include "database.h"

#include <algorithm>
#include <array>
#include <shared_mutex>

namespace axiom {
namespace {
Status EncodeKey(uint32_t id, Slice user, std::string* encoded) {
    if (!user.valid()) return Status::InvalidArgument("null user key");
    *encoded = ColumnFamilyRegistry::Prefix(id);
    if (user.size() > UINT32_MAX - encoded->size())
        return Status::InvalidArgument("key plus family prefix exceeds format limit");
    if (!user.empty()) encoded->append(user.data(), user.size());
    return Status::OK();
}
class FamilyIterator final : public Iterator {
public:
    FamilyIterator(std::unique_ptr<Iterator> iterator, std::string prefix, Status error = {})
        : iterator_(std::move(iterator)), prefix_(std::move(prefix)), error_(std::move(error)) {}
    void Seek(Slice key) override { SeekKey(key, false); }
    void SeekForPrev(Slice key) override { SeekKey(key, true); }
    void SeekToFirst() override { if (iterator_) { error_ = {}; iterator_->SeekToFirst(); } }
    void SeekToLast() override { if (iterator_) { error_ = {}; iterator_->SeekToLast(); } }
    void Next() override { if (Valid()) iterator_->Next(); }
    void Prev() override { if (Valid()) iterator_->Prev(); }
    bool Valid() const override {
        if (!error_.ok() || !iterator_ || !iterator_->Valid()) return false;
        const auto key = iterator_->key();
        if (key.size() < prefix_.size() || std::memcmp(key.data(), prefix_.data(), prefix_.size()) != 0) {
            error_ = Status::Corruption("iterator escaped its column family"); return false;
        }
        return true;
    }
    Slice key() const override {
        if (!Valid()) return {};
        const auto key = iterator_->key();
        return {key.data() + prefix_.size(), key.size() - prefix_.size()};
    }
    Slice value() const override { return Valid() ? iterator_->value() : Slice{}; }
    Status status() const override {
        if (!error_.ok()) return error_;
        return iterator_ ? iterator_->status() : Status::InvalidArgument("invalid iterator");
    }
private:
    void SeekKey(Slice key, bool reverse) {
        if (!iterator_) return;
        if (!key.valid() || key.size() > UINT32_MAX - prefix_.size()) {
            error_ = Status::InvalidArgument("invalid iterator key"); return;
        }
        std::string encoded = prefix_;
        if (!key.empty()) encoded.append(key.data(), key.size());
        error_ = {};
        if (reverse) iterator_->SeekForPrev(encoded); else iterator_->Seek(encoded);
    }
    std::unique_ptr<Iterator> iterator_;
    std::string prefix_;
    mutable Status error_;
};
}

struct DB::Impl {
    Options options;
    std::unique_ptr<Database> engine;
    ColumnFamilyRegistry registry;
    std::shared_ptr<const void> identity = std::make_shared<const char>(0);
    mutable std::shared_mutex families;
    Status registry_error;
    bool closed = false;
    Impl(Options opts, std::string directory) : options(std::move(opts)), registry(std::move(directory)) {}
    Status Ready() const {
        if (closed) return Status::ShutdownInProgress("database is closed");
        return registry_error;
    }
    Status Family(const ColumnFamilyHandle& family, const std::shared_ptr<const void>& owner) const {
        auto status = Ready();
        if (!status.ok()) return status;
        if (owner != identity) return Status::InvalidArgument("column family belongs to another database");
        const auto* entry = registry.Find(family.id());
        if (!entry || entry->state != ColumnFamilyRegistry::State::kLive)
            return Status::InvalidArgument("unknown or dropped column family");
        return Status::OK();
    }
    Status FinishDrop(ColumnFamilyRegistry::Entry& entry) {
        const auto status = engine->DeleteRange(ColumnFamilyRegistry::Prefix(entry.id),
                                                 ColumnFamilyRegistry::Limit(entry.id));
        if (!status.ok()) return status;
        engine->ForceFlush();
        entry.state = ColumnFamilyRegistry::State::kDropped;
        return registry.Persist();
    }
};

DB::DB(std::unique_ptr<Impl> implementation) : impl_(std::move(implementation)) {
    default_.id_ = 0; default_.name_ = "default"; default_.owner_ = impl_->identity;
}
DB::~DB() = default;

Status DB::Open(const Options& options, const std::string& directory, std::unique_ptr<DB>* result) {
    if (!result || directory.empty() || directory.find('\0') != std::string::npos ||
        options.memory_budget_bytes < (1u << 20) || options.memtable_shards == 0 ||
        options.memtable_shards > 1024 || options.flush_threads == 0 ||
        options.compaction_threads == 0 || options.merge_partitions == 0 ||
        options.k_l0 < 2 || options.k_general < 2 || options.l0_generations < 2 ||
        options.routing_bits == 0 || options.routing_bits > 40 || options.routing_lookahead_bits == 0 ||
        options.routing_lookahead_bits > 32)
        return Status::InvalidArgument("invalid database options or output");
    try {
        DatabaseConfig config;
        config.data_directory = directory;
        config.column_family_key_space = true;
        config.create_if_missing = options.create_if_missing;
        config.error_if_exists = options.error_if_exists;
        config.disable_wal = options.disable_wal;
        config.size_tiered = true; config.rolling_bottom = true;
        config.optional_compaction_mode = OptionalCompactionMode::kPaced;
        config.memtable_pipeline_budget_bytes = options.memory_budget_bytes;
        config.resident_pipeline_budget_bytes = 0;
        config.num_memtables = options.memtable_shards;
        config.max_memtable_size = options.memtable_bytes ? options.memtable_bytes : static_cast<size_t>(
            static_cast<__uint128_t>(options.memory_budget_bytes) * (11960320u * uint64_t{32}) /
            637534208 / options.memtable_shards);
        if (config.max_memtable_size < 4096 || config.max_memtable_size > options.memory_budget_bytes)
            return Status::InvalidArgument("invalid memtable size for memory budget");
        config.adaptive_memtable_shards = options.adaptive_memtable_shards;
        config.memtable_expected_entry_bytes = 128;
        config.max_immutable_memtable_sets = 4;
        config.flush_backlog_slowdown_sets = 2; config.flush_backlog_stop_sets = 4;
        config.delayed_write_bytes_per_sec = 33554432;
        config.l0_max_generations = options.l0_generations; config.l0_full_speed_generations = 2;
        config.k_l0 = options.k_l0; config.k_general = options.k_general;
        config.num_flush_threads = options.flush_threads;
        config.num_flush_sort_threads = 0;
        config.num_compaction_threads = options.compaction_threads;
        config.merge_partitions = options.merge_partitions;
        config.align_small_records = options.align_small_records;
        config.page_cache_bytes = 65536; config.page_cache_share_pipeline = true;
        config.fold_idle_ms = 3000; config.fold_min_runs = 2; config.fold_l0_min_runs = 1;
        config.trlmap_bit_space_power = options.routing_bits;
        config.trlmap_lookahead_bits = options.routing_lookahead_bits;
        config.trlmap_governor_fpr = 0.05; config.trlmap_widen_poll_ms = 100;
        config.malloc_trim_interval_ms = 1000;
        auto impl = std::make_unique<Impl>(options, directory);
        impl->engine = std::make_unique<Database>(config);
        auto status = impl->registry.Open(false, false);
        if (!status.ok()) return status;
        for (auto& entry : impl->registry.entries) {
            if (entry.state != ColumnFamilyRegistry::State::kDropPending) continue;
            if (!options.disable_wal) return Status::NotSupported("pending family drop requires WAL-off batch support");
            status = impl->FinishDrop(entry);
            if (!status.ok()) return status;
        }
        *result = std::unique_ptr<DB>(new DB(std::move(impl)));
        return Status::OK();
    } catch (const std::system_error& error) {
        if (error.code() == std::errc::no_such_file_or_directory) return Status::NotFound(error.what());
        return Status(Status::FromError(error.code()).code(), error.what());
    } catch (const std::invalid_argument& error) { return Status::InvalidArgument(error.what()); }
    catch (const std::exception& error) { return Status::IOError(error.what()); }
}

const ColumnFamilyHandle& DB::DefaultColumnFamily() const { return default_; }
std::unique_ptr<ColumnFamilyHandle> DB::MakeHandle(uint32_t id, const std::string& name) const {
    auto result = std::make_unique<ColumnFamilyHandle>();
    result->id_ = id; result->name_ = name; result->owner_ = impl_->identity;
    return result;
}
Status DB::CreateColumnFamily(Slice name, const ColumnFamilyOptions&,
                              std::unique_ptr<ColumnFamilyHandle>* handle) {
    if (!handle || !name.valid() || name.empty()) return Status::InvalidArgument("invalid family name or output");
    std::unique_lock<std::shared_mutex> lock(impl_->families);
    auto status = impl_->Ready();
    if (!status.ok()) return status;
    for (const auto& entry : impl_->registry.entries)
        if (entry.state == ColumnFamilyRegistry::State::kLive && Slice(entry.name).compare(name) == 0)
            return Status::InvalidArgument("column family already exists");
    if (impl_->registry.next_id > UINT32_MAX) return Status::InvalidArgument("column family ids exhausted");
    auto result = MakeHandle(static_cast<uint32_t>(impl_->registry.next_id), name.ToString());
    impl_->registry.entries.push_back({result->id(), ColumnFamilyRegistry::State::kLive, result->name()});
    ++impl_->registry.next_id;
    status = impl_->registry.Persist();
    if (!status.ok()) { impl_->registry_error = status; return status; }
    *handle = std::move(result);
    return Status::OK();
}
Status DB::GetColumnFamily(Slice name, std::unique_ptr<ColumnFamilyHandle>* handle) const {
    if (!handle || !name.valid()) return Status::InvalidArgument("invalid family lookup");
    std::shared_lock<std::shared_mutex> lock(impl_->families);
    const auto status = impl_->Ready();
    if (!status.ok()) return status;
    for (const auto& entry : impl_->registry.entries)
        if (entry.state == ColumnFamilyRegistry::State::kLive && Slice(entry.name).compare(name) == 0) {
            *handle = MakeHandle(entry.id, entry.name); return Status::OK();
        }
    return Status::NotFound("column family does not exist");
}
Status DB::ListColumnFamilies(std::vector<ColumnFamilyDescriptor>* families) const {
    if (!families) return Status::InvalidArgument("null family list");
    families->clear();
    std::shared_lock<std::shared_mutex> lock(impl_->families);
    const auto status = impl_->Ready();
    if (!status.ok()) return status;
    for (const auto& entry : impl_->registry.entries)
        if (entry.state == ColumnFamilyRegistry::State::kLive) families->push_back({entry.id, entry.name});
    return Status::OK();
}
Status DB::DropColumnFamily(const ColumnFamilyHandle& family) {
    std::unique_lock<std::shared_mutex> lock(impl_->families);
    auto status = impl_->Family(family, family.owner_.lock());
    if (!status.ok()) return status;
    if (family.id() == 0) return Status::InvalidArgument("cannot drop the default family");
    if (!impl_->options.disable_wal) return Status::NotSupported("column family drop requires WAL-off batch support");
    auto* entry = impl_->registry.Find(family.id());
    entry->state = ColumnFamilyRegistry::State::kDropPending;
    status = impl_->registry.Persist();
    if (status.ok()) {
        try { status = impl_->FinishDrop(*entry); }
        catch (const std::system_error& error) { status = Status::FromError(error.code()); }
    }
    if (!status.ok()) impl_->registry_error = status;
    return status;
}

Status DB::Put(const WriteOptions& options, Slice key, Slice value) {
    return Put(options, default_, key, value);
}
Status DB::Put(const WriteOptions& options, const ColumnFamilyHandle& family, Slice key, Slice value) {
    std::shared_lock<std::shared_mutex> lock(impl_->families);
    auto status = impl_->Family(family, family.owner_.lock());
    std::string encoded;
    if (status.ok()) status = EncodeKey(family.id(), key, &encoded);
    return status.ok() ? impl_->engine->Put(options, encoded, value) : status;
}
Status DB::Delete(const WriteOptions& options, Slice key) { return Delete(options, default_, key); }
Status DB::Delete(const WriteOptions& options, const ColumnFamilyHandle& family, Slice key) {
    std::shared_lock<std::shared_mutex> lock(impl_->families);
    auto status = impl_->Family(family, family.owner_.lock());
    std::string encoded;
    if (status.ok()) status = EncodeKey(family.id(), key, &encoded);
    return status.ok() ? impl_->engine->Delete(options, encoded) : status;
}
Status DB::DeleteRange(const WriteOptions& options, Slice begin, Slice end) {
    return DeleteRange(options, default_, begin, end);
}
Status DB::DeleteRange(const WriteOptions& options, const ColumnFamilyHandle& family, Slice begin, Slice end) {
    std::shared_lock<std::shared_mutex> lock(impl_->families);
    auto status = impl_->Family(family, family.owner_.lock());
    std::string first, last;
    if (status.ok()) status = EncodeKey(family.id(), begin, &first);
    if (status.ok()) status = EncodeKey(family.id(), end, &last);
    return status.ok() ? impl_->engine->DeleteRange(options, first, last) : status;
}

Status DB::Write(const WriteOptions& options, const WriteBatch& batch) {
    std::shared_lock<std::shared_mutex> lock(impl_->families);
    auto status = impl_->Ready();
    if (!status.ok()) return status;
    if (batch.owner_bound_ && batch.owner_.lock() != impl_->identity)
        return Status::InvalidArgument("batch family handles belong to another database");
    struct Encoder : WriteBatch::Handler {
        const ColumnFamilyRegistry& registry;
        WriteBatch encoded;
        explicit Encoder(const ColumnFamilyRegistry& r) : registry(r) {}
        Status Record(WriteBatch::Type type, uint32_t id, Slice key, Slice value) override {
            const auto* family = registry.Find(id);
            if (!family || family->state != ColumnFamilyRegistry::State::kLive)
                return Status::InvalidArgument("batch contains unknown or dropped family id");
            std::string first, last;
            auto status = EncodeKey(id, key, &first);
            if (!status.ok()) return status;
            switch (type) {
            case WriteBatch::Type::kPut: return encoded.Put(first, value);
            case WriteBatch::Type::kDelete: return encoded.Delete(first);
            case WriteBatch::Type::kMerge: return encoded.Merge(first, value);
            case WriteBatch::Type::kDeleteRange:
                status = EncodeKey(id, value, &last);
                return status.ok() ? encoded.DeleteRange(first, last) : status;
            }
            return Status::InvalidArgument("unknown batch operation");
        }
    } encoder(impl_->registry);
    status = batch.Iterate(encoder);
    return status.ok() ? impl_->engine->Write(options, encoder.encoded) : status;
}

Snapshot DB::GetSnapshot() {
    std::shared_lock<std::shared_mutex> lock(impl_->families);
    if (!impl_->Ready().ok()) throw std::system_error(std::make_error_code(std::errc::operation_canceled), impl_->Ready().ToString());
    return impl_->engine->GetSnapshot();
}
Status DB::Get(const ReadOptions& options, Slice key, std::vector<uint8_t>* value) {
    return Get(options, default_, key, value);
}
Status DB::Get(const ReadOptions& options, const ColumnFamilyHandle& family, Slice key, std::vector<uint8_t>* value) {
    uint64_t sequence;
    return GetWithSeq(options, family, key, value, &sequence);
}
Status DB::GetWithSeq(const ReadOptions& options, Slice key, std::vector<uint8_t>* value, uint64_t* sequence) {
    return GetWithSeq(options, default_, key, value, sequence);
}
Status DB::GetWithSeq(const ReadOptions& options, const ColumnFamilyHandle& family, Slice key,
                      std::vector<uint8_t>* value, uint64_t* sequence) {
    if (value) value->clear();
    if (sequence) *sequence = UINT64_MAX;
    std::shared_lock<std::shared_mutex> lock(impl_->families);
    auto status = impl_->Family(family, family.owner_.lock());
    std::string encoded;
    if (status.ok()) status = EncodeKey(family.id(), key, &encoded);
    return status.ok() ? impl_->engine->GetWithSeq(options, encoded, value, sequence) : status;
}

Status DB::MultiGet(const ReadOptions& options, const Slice* keys, size_t count,
                    std::vector<uint8_t>* values, Status* statuses) {
    return MultiGet(options, nullptr, keys, count, values, statuses);
}
Status DB::MultiGet(const ReadOptions& options, const ColumnFamilyHandle* const* families,
                    const Slice* keys, size_t count, std::vector<uint8_t>* values, Status* statuses) {
    if (count == 0) return Status::OK();
    if (!keys || !values || !statuses) return Status::InvalidArgument("null MultiGet array");
    std::shared_lock<std::shared_mutex> lock(impl_->families);
    auto setup = impl_->Ready();
    ReadOptions read = options;
    try { if (setup.ok() && !read.snapshot) read.snapshot = impl_->engine->GetSnapshot(); }
    catch (const std::system_error& error) { setup = Status::FromError(error.code()); }
    if (!setup.ok()) {
        for (size_t i = 0; i < count; ++i) { values[i].clear(); statuses[i] = setup; }
        return setup;
    }
    for (size_t begin = 0; begin < count;) {
        const size_t n = std::min(size_t{64}, count - begin);
        std::array<std::string, 64> encoded;
        std::array<Slice, 64> internal;
        std::array<Status, 64> validation;
        for (size_t i = 0; i < n; ++i) {
            const auto* family = families ? families[begin + i] : &default_;
            validation[i] = family ? impl_->Family(*family, family->owner_.lock()) :
                Status::InvalidArgument("null column family");
            if (validation[i].ok()) validation[i] = EncodeKey(family->id(), keys[begin + i], &encoded[i]);
            internal[i] = validation[i].ok() ? Slice(encoded[i]) : Slice(nullptr, 1);
        }
        const auto status = impl_->engine->MultiGet(read, internal.data(), n, values + begin, statuses + begin);
        for (size_t i = 0; i < n; ++i) if (!validation[i].ok()) statuses[begin + i] = validation[i];
        if (!status.ok()) {
            for (size_t i = begin + n; i < count; ++i) { values[i].clear(); statuses[i] = status; }
            return status;
        }
        begin += n;
    }
    return Status::OK();
}

std::unique_ptr<Iterator> DB::NewIterator(const ReadOptions& options) { return NewIterator(options, default_); }
std::unique_ptr<Iterator> DB::NewIterator(const ReadOptions& options, const ColumnFamilyHandle& family) {
    std::shared_lock<std::shared_mutex> lock(impl_->families);
    auto status = impl_->Family(family, family.owner_.lock());
    auto prefix = ColumnFamilyRegistry::Prefix(family.id());
    std::string lower = prefix, upper = ColumnFamilyRegistry::Limit(family.id());
    if (status.ok() && options.iterate_lower_bound) status = EncodeKey(family.id(), *options.iterate_lower_bound, &lower);
    if (status.ok() && options.iterate_upper_bound) status = EncodeKey(family.id(), *options.iterate_upper_bound, &upper);
    if (!status.ok()) return std::make_unique<FamilyIterator>(nullptr, std::move(prefix), status);
    ReadOptions read = options;
    read.iterate_lower_bound = lower; read.iterate_upper_bound = upper;
    return std::make_unique<FamilyIterator>(impl_->engine->NewIterator(read), std::move(prefix));
}
Status DB::Flush() {
    std::shared_lock<std::shared_mutex> lock(impl_->families);
    const auto status = impl_->Ready();
    if (!status.ok()) return status;
    try { impl_->engine->ForceFlush(); return Status::OK(); }
    catch (const std::system_error& error) { return Status::FromError(error.code()); }
}
Status DB::Close() {
    std::unique_lock<std::shared_mutex> lock(impl_->families);
    if (impl_->closed) return Status::OK();
    try { impl_->engine->Shutdown(); impl_->closed = true; return Status::OK(); }
    catch (const std::system_error& error) { return Status::FromError(error.code()); }
}
bool DB::GetIntProperty(Slice name, uint64_t* value) const {
    std::shared_lock<std::shared_mutex> lock(impl_->families);
    return !impl_->closed && impl_->engine->GetIntProperty(name, value);
}
} // namespace axiom
