#include "axiom/db.h"
#include "axiom/sst_file_writer.h"
#include <thread>
#include "column_family_registry.h"
#include "database.h"
#include "transaction_lock_manager.h"
#include "transaction_write_set.h"
#include "merge_operator_registry.h"
#include "merge_accumulator.h"
#include "compaction_filter_registry.h"
#include "external_run.h"
#include "checkpoint_image.h"
#include "database_identity.h"
#include "options_file.h"
#include "db_options.h"
#include "uring_read.h"
#include "read_stage_timing.h"
#include <cmath>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <condition_variable>
#include <map>
#include <set>
#include <shared_mutex>

namespace axiom {
namespace {
// The family lease still excludes Close's physical retirement. Only cold
// administrative admission is cancellable; ordinary shared/key policy is
// unchanged. Native admission waiters alone must not make each Get release
// acquire the context event mutex.
class FamilyMutex {
public:
    void Bind(IoRetryContext* context) noexcept { context_ = context; }
    IoRetryContext& Context() const noexcept { return *context_; }
    void lock() { mutex_.lock(); }
    bool try_lock() { return mutex_.try_lock(); }
    void unlock() { mutex_.unlock(); Notify(); }
    void lock_shared() { mutex_.lock_shared(); }
    bool try_lock_shared() { return mutex_.try_lock_shared(); }
    void unlock_shared() { mutex_.unlock_shared(); Notify(); }
    class Waiter {
    public:
        explicit Waiter(FamilyMutex& mutex) : mutex_(mutex) {
            mutex_.waiters_.fetch_add(1, std::memory_order_seq_cst);
        }
        ~Waiter() { mutex_.waiters_.fetch_sub(1, std::memory_order_seq_cst); }
        Waiter(const Waiter&) = delete;
        Waiter& operator=(const Waiter&) = delete;
    private:
        FamilyMutex& mutex_;
    };
private:
    void Notify() noexcept {
        if (waiters_.load(std::memory_order_seq_cst) != 0 && context_)
            context_->NotifyAdmissionWaiters();
    }
    std::shared_mutex mutex_;
    std::atomic<size_t> waiters_{0};
    // Bound once before Open publishes Impl. engine is declared before this
    // mutex, is never reset by Close, and therefore outlives every release.
    IoRetryContext* context_ = nullptr;
};
struct PendingWrite { RecordType type = RecordType::kPut; std::string bytes; };
using IteratorWrites = std::map<std::string, PendingWrite, std::less<>>;
struct LockRequests final : WriteBatch::Handler {
    std::vector<TransactionLockManager::Request> requests;
    Status Record(WriteBatch::Type type, uint32_t, Slice key, Slice value) override {
        requests.push_back({key, value, type == WriteBatch::Type::kDeleteRange});
        return Status::OK();
    }
};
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
    FamilyIterator(std::unique_ptr<Iterator> iterator, std::string prefix, Status error = {},
                   bool ttl = false, uint64_t read_time = 0)
        : iterator_(std::move(iterator)), prefix_(std::move(prefix)), error_(std::move(error)),
          ttl_(ttl), read_time_(read_time) {}
    void Seek(Slice key) override { SeekKey(key, false); }
    void SeekForPrev(Slice key) override { SeekKey(key, true); }
    void SeekToFirst() override { if (iterator_) { error_ = {}; iterator_->SeekToFirst(); SkipExpired(false); } }
    void SeekToLast() override { if (iterator_) { error_ = {}; iterator_->SeekToLast(); SkipExpired(true); } }
    void Next() override { if (Valid()) { iterator_->Next(); SkipExpired(false); } }
    void Prev() override { if (Valid()) { iterator_->Prev(); SkipExpired(true); } }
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
    Slice value() const override { return Valid() ? (ttl_ ? payload_ : iterator_->value()) : Slice{}; }
    Status status() const override {
        if (!error_.ok()) return error_;
        return iterator_ ? iterator_->status() : Status::InvalidArgument("invalid iterator");
    }
private:
    void SkipExpired(bool reverse) {
        if (!ttl_) return;
        payload_ = {};
        while (iterator_->Valid()) {
            const auto status = TtlValue::Visible(iterator_->value(), read_time_, &payload_);
            if (status.ok()) return;
            if (!status.IsNotFound()) { error_ = status; return; }
            if (reverse) iterator_->Prev(); else iterator_->Next();
        }
    }
    void SeekKey(Slice key, bool reverse) {
        if (!iterator_) return;
        if (!key.valid() || key.size() > UINT32_MAX - prefix_.size()) {
            error_ = Status::InvalidArgument("invalid iterator key"); return;
        }
        std::string encoded = prefix_;
        if (!key.empty()) encoded.append(key.data(), key.size());
        error_ = {};
        if (reverse) iterator_->SeekForPrev(encoded); else iterator_->Seek(encoded);
        SkipExpired(reverse);
    }
    std::unique_ptr<Iterator> iterator_;
    std::string prefix_;
    mutable Status error_;
    bool ttl_;
    uint64_t read_time_;
    Slice payload_;
};
}

struct DB::Impl {
    Options options;
    std::unique_ptr<Database> engine;
    std::shared_ptr<MergeOperatorRegistry> merge_operators;
    std::shared_ptr<CompactionFilterRegistry> compaction_filters;
    ColumnFamilyRegistry registry;
    std::shared_ptr<const void> identity = std::make_shared<const char>(0);
    mutable FamilyMutex families;
    // Completion barriers do not mutate the registry or bypass key tracking.
    // They register while holding families, then retain native lifetime here
    // without delaying first transaction activation. Only these cold calls
    // touch the counter; ordinary reads and nonempty writes do not.
    std::mutex cold_mutex;
    std::condition_variable cold_changed;
    size_t cold_operations = 0;
    struct ColdOperation {
        explicit ColdOperation(std::shared_ptr<Impl> implementation)
            : owner(std::move(implementation)) {
            std::lock_guard<std::mutex> lock(owner->cold_mutex);
            ++owner->cold_operations;
        }
        ~ColdOperation() {
            bool last;
            {
                std::lock_guard<std::mutex> lock(owner->cold_mutex);
                last = --owner->cold_operations == 0;
            }
            if (last) owner->cold_changed.notify_all();
        }
        ColdOperation(const ColdOperation&) = delete;
        ColdOperation& operator=(const ColdOperation&) = delete;
        // This owner outlives both the native call and the final notification.
        // Completion must never reacquire families: Close may hold it while
        // waiting for this count to reach zero.
        std::shared_ptr<Impl> owner;
    };
    // Activation drains pre-existing writers once, under exclusive family
    // ownership. Thereafter every writer participates, including intervals
    // with no live transactions, so starting another transaction needs only
    // shared family ownership. This flag is protected by families and sticky.
    bool key_access_enabled = false;
    std::once_flag transaction_activation;
    std::atomic<size_t> transactions{0};
    TransactionLockManager transaction_locks;
    std::atomic<uint64_t> write_epoch{0};
    std::function<void()> transaction_validation_test_hook;
    std::function<void(bool)> transaction_activation_test_hook;
    std::function<void(const char*)> checkpoint_test_hook;
    struct KeyAccessGuard {
        Impl& db;
        TransactionLockManager::OwnerId owner = 0;
        bool temporary = false;
        Status status;
        KeyAccessGuard(Impl& database, const TransactionLockManager::Request* requests, size_t count,
                         int64_t timeout_ms, bool no_wait, std::shared_lock<FamilyMutex>& family_lock,
                         TransactionLockManager::OwnerId existing = 0) : db(database), owner(existing) {
            if (timeout_ms < 0) { status = Status::InvalidArgument("negative transaction lock timeout"); return; }
            if (count == 0 || (!owner && !db.key_access_enabled)) return;
            temporary = owner == 0;
            // A sleeping lock waiter must not hold the family registry lock:
            // close/drop and the lock owner's commit must remain able to run.
            family_lock.unlock();
            try {
                status = temporary
                    ? db.transaction_locks.RegisterAndAcquire(&owner, requests, count,
                        std::chrono::milliseconds(timeout_ms), no_wait)
                    : db.transaction_locks.Acquire(owner, requests, count,
                        std::chrono::milliseconds(timeout_ms), no_wait);
                family_lock.lock();
                if (status.ok()) status = db.Ready();
            } catch (...) {
                if (temporary) { db.transaction_locks.Release(owner); temporary = false; }
                throw;
            }
        }
        void Published(const Status& result) const {
            if (db.key_access_enabled && result.ok()) db.write_epoch.fetch_add(1, std::memory_order_release);
        }
        void Release() { if (temporary && owner) db.transaction_locks.Release(std::exchange(owner, 0)); }
        ~KeyAccessGuard() { Release(); }
    };
    Status registry_error;
    std::atomic<bool> ingest_recovery_required{false};
    bool closed = false;
    std::atomic<bool> close_requested{false};
    Status close_status;
    Impl(Options opts, std::string directory) : options(std::move(opts)), registry(std::move(directory)) {}
    Status Ready() const {
        if (close_requested.load(std::memory_order_acquire))
            return Status::ShutdownInProgress("database is closing or closed");
        if (ingest_recovery_required.load(std::memory_order_acquire))
            return Status::Incomplete("external publication requires reopen");
        return registry_error;
    }
    // Recoverable background failures stop new mutations without making
    // existing snapshots, reads or rollback unavailable.
    Status Writable() const {
        const auto status = Ready();
        return status.ok() ? engine->CheckWriteAdmission() : status;
    }
    Status LockAdministrative(std::unique_lock<FamilyMutex>& lock) const {
        const auto admission = [&]() -> Status {
            // Only immutable/atomic/native admission state is inspected
            // outside families. Registry errors remain protected by the
            // caller's post-acquisition Writable check.
            if (close_requested.load(std::memory_order_acquire))
                return Status::ShutdownInProgress("database is closing or closed");
            if (ingest_recovery_required.load(std::memory_order_acquire))
                return Status::Incomplete("external publication requires reopen");
            return engine->CheckWriteAdmission();
        };
        auto status = admission();
        if (!status.ok()) return status;
        if (lock.try_lock()) return {};
        // Arm before rechecking the predicate. Releases before registration
        // are seen by try_lock; later releases publish an event. Failure
        // publication uses the same context event, including a held Flush.
        FamilyMutex::Waiter family_waiter(families);
        IoRetryContext::AdmissionWait waiter(families.Context());
        families.Context().NotifyForTesting("family-admin-wait");
        for (;;) {
            const uint64_t epoch = waiter.epoch();
            status = admission();
            if (!status.ok()) return status;
            if (lock.try_lock()) return {};
            waiter.Wait(epoch);
        }
    }
    uint64_t Ttl(uint32_t family) const {
        const auto* entry = registry.Find(family);
        return entry ? entry->ttl_seconds : 0;
    }
    Status Unwrap(uint32_t family, const Snapshot& snapshot, std::vector<uint8_t>* value) const {
        return !Ttl(family) ? Status::OK() : TtlValue::Unwrap(
            snapshot ? snapshot.read_time_micros() : compaction_filters->NowMicros(), value);
    }
    // Owner equivalence, not owner_.lock() == identity: lock() was a CAS plus a
    // release on the one identity control block per key operation, from every
    // caller thread. Equivalent while identity is alive (it is, here); an
    // empty or foreign handle compares unequal exactly as a null lock() did.
    bool Owns(const std::weak_ptr<const void>& owner) const {
        return !owner.owner_before(identity) && !identity.owner_before(owner);
    }
    Status Family(const ColumnFamilyHandle& family, const std::weak_ptr<const void>& owner) const {
        auto status = Ready();
        if (!status.ok()) return status;
        if (!Owns(owner)) return Status::InvalidArgument("column family belongs to another database");
        const auto* entry = registry.Find(family.id());
        if (!entry || entry->state != ColumnFamilyRegistry::State::kLive)
            return Status::InvalidArgument("unknown or dropped column family");
        return Status::OK();
    }
    Status FinishDrop(ColumnFamilyRegistry::Entry& entry) {
        // The registry's durable drop intent precedes this tombstone. With
        // WAL enabled, make the tombstone durable before publishing kDropped;
        // recovery can safely repeat a pending drop using its unrecycled id.
        WriteOptions write;
        write.sync = !options.disable_wal;
        const auto status = engine->DeleteRange(write, ColumnFamilyRegistry::Prefix(entry.id),
                                                 ColumnFamilyRegistry::Limit(entry.id));
        if (!status.ok()) return status;
        engine->ForceFlush();
        entry.state = ColumnFamilyRegistry::State::kDropped;
        return registry.Persist();
    }
};

DB::DB(std::shared_ptr<Impl> implementation) : impl_(std::move(implementation)) {
    default_.id_ = 0; default_.name_ = "default"; default_.owner_ = impl_->identity;
}
DB::~DB() {
    (void)Close();
    // Surviving transactions retain Impl for safe destruction, never to keep
    // an application-destroyed DB writable after a failed close.
    std::unique_lock<FamilyMutex> lock(impl_->families);
    impl_->closed = true;
}

Status DB::Open(const Options& options, const std::string& directory, std::unique_ptr<DB>* result) {
    if (!result || directory.empty() || directory.find('\0') != std::string::npos ||
        options.memory_budget_bytes < (1u << 20) || options.memtable_shards == 0 ||
        options.memtable_shards > 1024 || options.flush_threads == 0 ||
        options.compaction_threads == 0 || options.merge_partitions == 0 ||
        options.k_l0 < 2 || options.k_general < 2 || options.l0_generations < 2 ||
        options.routing_bits == 0 || options.routing_bits > 40 || options.routing_lookahead_bits == 0 ||
        options.routing_lookahead_bits > 32 || !std::isfinite(options.routing_fill_target) ||
        options.routing_fill_target < 0 || options.routing_fill_target >= 1)
        return Status::InvalidArgument("invalid database options or output");
    for (const auto& [name, ttl] : options.ttl_seconds)
        if (name.empty() || ttl > UINT64_MAX / 1000000u)
            return Status::InvalidArgument("invalid TTL family or duration");
    try {
        const auto compatible = ValidatePersistedOptions(directory, options);
        if (!compatible.ok()) return compatible;
        DatabaseConfig config;
        const auto mapped = BuildPublicDatabaseConfig(options, directory, &config);
        if (!mapped.ok()) return mapped;
        auto impl = std::make_shared<Impl>(options, directory);
        config.ttl_seconds = options.ttl_seconds;
        impl->merge_operators = std::make_shared<MergeOperatorRegistry>(options.merge_operators);
        config.merge_operators = impl->merge_operators;
        impl->compaction_filters = std::make_shared<CompactionFilterRegistry>(options.compaction_filters, true, options.clock);
        config.compaction_filters = impl->compaction_filters;
        impl->engine = std::make_unique<Database>(config);
        impl->families.Bind(&impl->engine->shutdown_io_);
        auto status = impl->registry.Open(false, false);
        if (!status.ok()) return status;
        status = EnsureDatabaseIdentity(directory);
        if (!status.ok()) return status;
        status = PersistOptions(directory, options);
        if (!status.ok()) return status;
        for (auto& entry : impl->registry.entries) {
            if (entry.state != ColumnFamilyRegistry::State::kDropPending) continue;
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
Status DB::CreateColumnFamily(Slice name, const ColumnFamilyOptions& options,
                              std::unique_ptr<ColumnFamilyHandle>* handle) {
    return CreateColumnFamilyInternal(name, options, 0, handle);
}
Status DB::EnsureColumnFamily(Slice name, const ColumnFamilyOptions& options,
                              uint32_t expected_id, std::unique_ptr<ColumnFamilyHandle>* handle) {
    if (!expected_id) return Status::InvalidArgument("conditional creation requires a nonzero family id");
    return CreateColumnFamilyInternal(name, options, expected_id, handle);
}
Status DB::CreateColumnFamilyInternal(Slice name, const ColumnFamilyOptions& options,
                                      uint32_t expected_id, std::unique_ptr<ColumnFamilyHandle>* handle) {
    if (!handle || !name.valid() || name.empty() || options.ttl_seconds > UINT64_MAX / 1000000u)
        return Status::InvalidArgument("invalid family name, TTL, or output");
    std::unique_lock<FamilyMutex> lock(impl_->families, std::defer_lock);
    auto status = impl_->LockAdministrative(lock);
    if (status.ok()) status = impl_->Writable();
    if (!status.ok()) return status;
    for (const auto& entry : impl_->registry.entries) {
        if (entry.state != ColumnFamilyRegistry::State::kLive || Slice(entry.name).compare(name) != 0) continue;
        if (!expected_id) return Status::InvalidArgument("column family already exists");
        if (entry.id != expected_id) return Status::Aborted("column family identity changed");
        std::string merge_name, filter_name;
        status = MergeOperatorRegistry::Name(options.merge_operator, &merge_name);
        if (status.ok()) status = CompactionFilterRegistry::Name(options.compaction_filter, &filter_name);
        if (!status.ok()) return status;
        if (entry.merge_operator != merge_name || entry.compaction_filter != filter_name ||
            entry.ttl_seconds != options.ttl_seconds)
            return Status::InvalidArgument("conditional family options differ");
        auto result = MakeHandle(entry.id, entry.name);
        // A previous publication may have become visible without its directory
        // barrier completing. Recovery must settle that barrier before a
        // coordinator can acknowledge the operation's durable receipt.
        status = impl_->registry.Persist();
        if (!status.ok()) { impl_->registry_error = status; return status; }
        *handle = std::move(result);
        return Status::OK();
    }
    if (expected_id && impl_->registry.next_id != expected_id)
        return Status::Aborted("next column family identity changed");
    if (impl_->registry.next_id > UINT32_MAX) return Status::InvalidArgument("column family ids exhausted");
    auto result = MakeHandle(static_cast<uint32_t>(impl_->registry.next_id), name.ToString());
    std::string operator_name;
    status = MergeOperatorRegistry::Name(options.merge_operator, &operator_name);
    if (!status.ok()) return status;
    std::string filter_name;
    status = CompactionFilterRegistry::Name(options.compaction_filter, &filter_name);
    if (!status.ok()) return status;
    impl_->merge_operators->Install(result->id(), options.merge_operator, options.ttl_seconds);
    impl_->compaction_filters->Install(result->id(), options.compaction_filter, options.ttl_seconds);
    impl_->registry.entries.push_back({result->id(), ColumnFamilyRegistry::State::kLive,
                                      result->name(), std::move(operator_name), std::move(filter_name), options.ttl_seconds});
    ++impl_->registry.next_id;
    status = impl_->registry.Persist();
    if (!status.ok()) { impl_->registry_error = status; return status; }
    *handle = std::move(result);
    impl_->write_epoch.fetch_add(1, std::memory_order_release);
    return Status::OK();
}
Status DB::GetColumnFamily(Slice name, std::unique_ptr<ColumnFamilyHandle>* handle) const {
    if (!handle || !name.valid()) return Status::InvalidArgument("invalid family lookup");
    std::shared_lock<FamilyMutex> lock(impl_->families);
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
    std::shared_lock<FamilyMutex> lock(impl_->families);
    const auto status = impl_->Ready();
    if (!status.ok()) return status;
    for (const auto& entry : impl_->registry.entries)
        if (entry.state == ColumnFamilyRegistry::State::kLive) families->push_back({entry.id, entry.name});
    return Status::OK();
}
Status DB::DropColumnFamily(const ColumnFamilyHandle& family) {
    std::unique_lock<FamilyMutex> lock(impl_->families, std::defer_lock);
    auto status = impl_->LockAdministrative(lock);
    if (!status.ok()) return status;
    status = impl_->Family(family, family.owner_);
    if (!status.ok()) return status;
    status = impl_->Writable();
    if (!status.ok()) return status;
    if (family.id() == 0) return Status::InvalidArgument("cannot drop the default family");
    auto* entry = impl_->registry.Find(family.id());
    entry->state = ColumnFamilyRegistry::State::kDropPending;
    status = impl_->registry.Persist();
    if (status.ok()) {
        try { status = impl_->FinishDrop(*entry); }
        catch (const std::system_error& error) { status = Status::FromError(error.code()); }
    }
    if (!status.ok()) impl_->registry_error = status;
    else impl_->write_epoch.fetch_add(1, std::memory_order_release);
    return status;
}

Status DB::EnsureColumnFamilyDropped(Slice name, uint32_t expected_id) {
    if (!name.valid() || name.empty() || !expected_id)
        return Status::InvalidArgument("conditional drop requires a name and nonzero family id");
    std::unique_lock<FamilyMutex> lock(impl_->families, std::defer_lock);
    auto status = impl_->LockAdministrative(lock);
    if (status.ok()) status = impl_->Writable();
    if (!status.ok()) return status;
    auto* entry = impl_->registry.Find(expected_id);
    if (!entry || Slice(entry->name).compare(name) != 0)
        return Status::Aborted("column family identity does not match drop intent");
    if (entry->state == ColumnFamilyRegistry::State::kDropped) {
        // Settle an earlier uncertain catalog rename without touching a new
        // family which happens to use this historical entry's name.
        status = impl_->registry.Persist();
    } else {
        entry->state = ColumnFamilyRegistry::State::kDropPending;
        status = impl_->registry.Persist();
        if (status.ok()) {
            try { status = impl_->FinishDrop(*entry); }
            catch (const std::system_error& error) { status = Status::FromError(error.code()); }
        }
        if (status.ok()) impl_->write_epoch.fetch_add(1, std::memory_order_release);
    }
    if (!status.ok()) impl_->registry_error = status;
    return status;
}

Status DB::Put(const WriteOptions& options, Slice key, Slice value) {
    return Put(options, default_, key, value);
}
Status DB::Put(const WriteOptions& options, const ColumnFamilyHandle& family, Slice key, Slice value) {
    std::shared_lock<FamilyMutex> lock(impl_->families);
    auto status = impl_->Family(family, family.owner_);
    if (status.ok()) status = impl_->Writable();
    std::string encoded;
    if (status.ok()) status = EncodeKey(family.id(), key, &encoded);
    if (!status.ok()) return status;
    const TransactionLockManager::Request request{encoded, {}, false};
    Impl::KeyAccessGuard guard(*impl_, &request, 1, options.lock_timeout_ms, options.no_slowdown, lock);
    if (!guard.status.ok()) return guard.status;
    // This scalar guard keeps the family lease while key tracking is disabled.
    // Close can still publish asynchronously, so retain the readiness check.
    status = !impl_->key_access_enabled ? Status::OK()
        : impl_->Family(family, family.owner_);
    if (status.ok()) status = impl_->Writable();
    if (!status.ok()) return status;
    std::vector<uint8_t> ttl_value;
    if (const uint64_t ttl = impl_->Ttl(family.id())) {
        status = TtlValue::Write(value, impl_->compaction_filters->NowMicros(), ttl, &ttl_value);
        if (!status.ok()) return status;
        value = {ttl_value.data(), ttl_value.size()};
    }
    status = impl_->engine->Put(options, encoded, value);
    guard.Published(status);
    return status;
}
Status DB::Merge(const WriteOptions& options, Slice key, Slice operand) {
    return Merge(options, default_, key, operand);
}
Status DB::Merge(const WriteOptions& options, const ColumnFamilyHandle& family, Slice key, Slice operand) {
    std::shared_lock<FamilyMutex> lock(impl_->families);
    auto status = impl_->Family(family, family.owner_);
    if (status.ok()) status = impl_->Writable();
    std::string encoded;
    if (status.ok()) status = EncodeKey(family.id(), key, &encoded);
    if (!status.ok()) return status;
    const TransactionLockManager::Request request{encoded, {}, false};
    Impl::KeyAccessGuard guard(*impl_, &request, 1, options.lock_timeout_ms, options.no_slowdown, lock);
    if (!guard.status.ok()) return guard.status;
    status = impl_->Family(family, family.owner_);
    if (status.ok()) status = impl_->Writable();
    if (!status.ok()) return status;
    std::vector<uint8_t> ttl_operand;
    if (const uint64_t ttl = impl_->Ttl(family.id())) {
        status = TtlValue::Write(operand, impl_->compaction_filters->NowMicros(), ttl, &ttl_operand);
        if (!status.ok()) return status;
        operand = {ttl_operand.data(), ttl_operand.size()};
    }
    status = impl_->engine->Merge(options, encoded, operand);
    guard.Published(status);
    return status;
}
Status DB::Delete(const WriteOptions& options, Slice key) { return Delete(options, default_, key); }
Status DB::Delete(const WriteOptions& options, const ColumnFamilyHandle& family, Slice key) {
    std::shared_lock<FamilyMutex> lock(impl_->families);
    auto status = impl_->Family(family, family.owner_);
    if (status.ok()) status = impl_->Writable();
    std::string encoded;
    if (status.ok()) status = EncodeKey(family.id(), key, &encoded);
    if (!status.ok()) return status;
    const TransactionLockManager::Request request{encoded, {}, false};
    Impl::KeyAccessGuard guard(*impl_, &request, 1, options.lock_timeout_ms, options.no_slowdown, lock);
    if (!guard.status.ok()) return guard.status;
    status = impl_->Family(family, family.owner_);
    if (status.ok()) status = impl_->Writable();
    if (!status.ok()) return status;
    status = impl_->engine->Delete(options, encoded);
    guard.Published(status);
    return status;
}
Status DB::DeleteRange(const WriteOptions& options, Slice begin, Slice end) {
    return DeleteRange(options, default_, begin, end);
}
Status DB::DeleteRange(const WriteOptions& options, const ColumnFamilyHandle& family, Slice begin, Slice end) {
    std::shared_lock<FamilyMutex> lock(impl_->families);
    auto status = impl_->Family(family, family.owner_);
    if (status.ok()) status = impl_->Writable();
    std::string first, last;
    if (status.ok()) status = EncodeKey(family.id(), begin, &first);
    if (status.ok()) status = EncodeKey(family.id(), end, &last);
    if (!status.ok()) return status;
    const TransactionLockManager::Request request{first, last, true};
    Impl::KeyAccessGuard guard(*impl_, &request, 1, options.lock_timeout_ms, options.no_slowdown, lock);
    if (!guard.status.ok()) return guard.status;
    status = impl_->Family(family, family.owner_);
    if (status.ok()) status = impl_->Writable();
    if (!status.ok()) return status;
    status = impl_->engine->DeleteRange(options, first, last);
    guard.Published(status);
    return status;
}

Status DB::Write(const WriteOptions& options, const WriteBatch& batch) {
    std::shared_lock<FamilyMutex> lock(impl_->families);
    auto status = batch.Count() ? impl_->Writable() : impl_->Ready();
    if (!status.ok()) return status;
    if (batch.owner_bound_ && !impl_->Owns(batch.owner_))
        return Status::InvalidArgument("batch family handles belong to another database");
    struct Encoder : WriteBatch::Handler {
        const ColumnFamilyRegistry& registry;
        WriteBatch encoded;
        uint64_t time;
        Encoder(const ColumnFamilyRegistry& r, uint64_t now) : registry(r), time(now) {}
        Status Record(WriteBatch::Type type, uint32_t id, Slice key, Slice value) override {
            const auto* family = registry.Find(id);
            if (!family || family->state != ColumnFamilyRegistry::State::kLive)
                return Status::InvalidArgument("batch contains unknown or dropped family id");
            std::string first, last;
            auto status = EncodeKey(id, key, &first);
            if (!status.ok()) return status;
            std::vector<uint8_t> ttl_value;
            if (family->ttl_seconds && (type == WriteBatch::Type::kPut || type == WriteBatch::Type::kMerge)) {
                status = TtlValue::Write(value, time, family->ttl_seconds, &ttl_value);
                if (!status.ok()) return status;
                value = {ttl_value.data(), ttl_value.size()};
            }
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
    } encoder(impl_->registry, impl_->compaction_filters->HasTtl() ? impl_->compaction_filters->NowMicros() : 0);
    status = batch.Iterate(encoder);
    if (!status.ok()) return status;
    LockRequests requests;
    if (impl_->key_access_enabled) {
        status = encoder.encoded.Iterate(requests);
        if (!status.ok()) return status;
    }
    Impl::KeyAccessGuard guard(*impl_, requests.requests.data(), requests.requests.size(),
                                      options.lock_timeout_ms, options.no_slowdown, lock);
    if (!guard.status.ok()) return guard.status;
    // The family lock may have been released for a lock wait. Revalidate ids
    // without encoding/copying the batch a second time.
    struct Families : WriteBatch::Handler {
        const ColumnFamilyRegistry& registry;
        explicit Families(const ColumnFamilyRegistry& r) : registry(r) {}
        Status Record(WriteBatch::Type, uint32_t id, Slice, Slice) override {
            const auto* family = registry.Find(id);
            return family && family->state == ColumnFamilyRegistry::State::kLive ? Status::OK() :
                Status::InvalidArgument("batch family was dropped during lock wait");
        }
    } families(impl_->registry);
    if (!requests.requests.empty()) { status = batch.Iterate(families); if (!status.ok()) return status; }
    status = batch.Count() ? impl_->Writable() : impl_->Ready();
    if (!status.ok()) return status;
    if (batch.Count() == 0) {
        // Owner and encoded-format checks above still precede admission. An
        // empty batch only captures/waits for an earlier WAL prefix, so it
        // needs native lifetime but no family-registry exclusion while waiting.
        Impl::ColdOperation operation(impl_);
        lock.unlock();
        operation.owner->families.Context().NotifyForTesting("cold-operation-unlocked");
        status = operation.owner->engine->Write(options, encoder.encoded);
        return status.ok() ? operation.owner->engine->CheckWriteAdmission() : status;
    }
    status = impl_->key_access_enabled
        ? impl_->engine->WriteKeyOwned(options, encoder.encoded)
        : impl_->engine->Write(options, encoder.encoded);
    guard.Published(status);
    return status;
}

Snapshot DB::GetSnapshot() {
    std::shared_lock<FamilyMutex> lock(impl_->families);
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
    std::shared_lock<FamilyMutex> lock(impl_->families);
    auto status = impl_->Family(family, family.owner_);
    std::string encoded;
    if (status.ok()) status = EncodeKey(family.id(), key, &encoded);
    if (status.ok()) status = impl_->engine->GetWithSeq(options, encoded, value, sequence);
    if (status.ok()) status = impl_->Unwrap(family.id(), options.snapshot, value);
    return status;
}

Status DB::MultiGet(const ReadOptions& options, const Slice* keys, size_t count,
                    std::vector<uint8_t>* values, Status* statuses) {
    return MultiGet(options, nullptr, keys, count, values, statuses);
}
Status DB::MultiGet(const ReadOptions& options, const ColumnFamilyHandle* const* families,
                    const Slice* keys, size_t count, std::vector<uint8_t>* values, Status* statuses) {
    if (count == 0) return Status::OK();
    if (!keys || !values || !statuses) return Status::InvalidArgument("null MultiGet array");
    std::shared_lock<FamilyMutex> lock(impl_->families);
    auto setup = impl_->Ready();
    ReadOptions read = options;
    try { if (setup.ok() && !read.snapshot) read.snapshot = impl_->engine->GetSnapshot(); }
    catch (const std::system_error& error) { setup = Status::FromError(error.code()); }
    if (!setup.ok()) {
        for (size_t i = 0; i < count; ++i) { values[i].clear(); statuses[i] = setup; }
        return setup;
    }
    constexpr size_t window = UringRead::BatchWindow();
    struct EncodedWindow {
        std::array<std::string, window> encoded;
        std::array<Status, window> validation;
    } first;
    std::unique_ptr<EncodedWindow> next;
    if (count > window) next = std::make_unique<EncodedWindow>();
    auto prepare = [&](size_t begin, size_t n, Slice* internal) {
        auto& batch = (begin / window) % 2 ? *next : first;
        for (size_t i = 0; i < n; ++i) {
            const auto* family = families ? families[begin + i] : &default_;
            batch.validation[i] = family ? impl_->Family(*family, family->owner_) :
                Status::InvalidArgument("null column family");
            if (batch.validation[i].ok())
                batch.validation[i] = EncodeKey(family->id(), keys[begin + i], &batch.encoded[i]);
            internal[i] = batch.validation[i].ok() ? Slice(batch.encoded[i]) : Slice(nullptr, 1);
        }
    };
    auto finish = [&](size_t begin, size_t n) {
        auto& batch = (begin / window) % 2 ? *next : first;
        for (size_t i = 0; i < n; ++i) {
            if (!batch.validation[i].ok()) statuses[begin + i] = batch.validation[i];
            else if (statuses[begin + i].ok()) {
                const auto* family = families ? families[begin + i] : &default_;
                statuses[begin + i] = impl_->Unwrap(family->id(), read.snapshot, values + begin + i);
            }
        }
    };
    struct SourceContext { decltype(prepare)* prepare_window; decltype(finish)* finish_window; } context{&prepare, &finish};
    const Database::MultiGetSource source{&context,
        +[](void* opaque, size_t begin, size_t n, Slice* internal) {
            (*static_cast<SourceContext*>(opaque)->prepare_window)(begin, n, internal);
        },
        +[](void* opaque, size_t begin, size_t n) {
            (*static_cast<SourceContext*>(opaque)->finish_window)(begin, n);
        }};
    return impl_->engine->MultiGet(read, count, values, statuses, source);
}

std::unique_ptr<Iterator> DB::NewIterator(const ReadOptions& options) { return NewIterator(options, default_); }
std::unique_ptr<Iterator> DB::NewIterator(const ReadOptions& options, const ColumnFamilyHandle& family) {
    std::shared_lock<FamilyMutex> lock(impl_->families);
    auto status = impl_->Family(family, family.owner_);
    auto prefix = ColumnFamilyRegistry::Prefix(family.id());
    std::string lower = prefix, upper = ColumnFamilyRegistry::Limit(family.id());
    if (status.ok() && options.iterate_lower_bound) status = EncodeKey(family.id(), *options.iterate_lower_bound, &lower);
    if (status.ok() && options.iterate_upper_bound) status = EncodeKey(family.id(), *options.iterate_upper_bound, &upper);
    if (!status.ok()) return std::make_unique<FamilyIterator>(nullptr, std::move(prefix), status);
    ReadOptions read = options;
    read.iterate_lower_bound = lower; read.iterate_upper_bound = upper;
    const bool ttl = impl_->Ttl(family.id()) != 0;
    try {
        if (ttl && !read.snapshot) read.snapshot = impl_->engine->GetSnapshot();
        return std::make_unique<FamilyIterator>(impl_->engine->NewIterator(read), std::move(prefix),
            Status{}, ttl, read.snapshot.read_time_micros());
    } catch (const std::system_error& error) {
        return std::make_unique<FamilyIterator>(nullptr, std::move(prefix), Status::FromError(error.code()));
    }
}
Status DB::Flush() {
    std::shared_lock<FamilyMutex> lock(impl_->families);
    const auto status = impl_->Ready();
    if (!status.ok()) return status;
    Impl::ColdOperation operation(impl_);
    lock.unlock();
    operation.owner->families.Context().NotifyForTesting("cold-operation-unlocked");
    try { operation.owner->engine->ForceFlush(); return operation.owner->engine->CheckWriteAdmission(); }
    catch (const std::system_error& error) { return Status::FromError(error.code()); }
}
Status DB::SyncWAL() {
    // Empty synchronous batches already capture a complete-frame ring prefix
    // and use the shared durability barrier, including FIFO WAL retirements.
    // Keep one implementation of that ordering and its sticky-error policy.
    try {
        WriteOptions options;
        options.sync = true;
        return Write(options, WriteBatch{});
    } catch (const std::bad_alloc&) { return Status::Busy("WAL sync allocation failed"); }
      catch (const std::system_error& error) { return Status::FromError(error.code()); }
}
Status DB::Resume() {
    std::shared_lock<FamilyMutex> lock(impl_->families);
    const auto status = impl_->Ready();
    return status.ok() ? impl_->engine->Resume() : status;
}
Status DB::CreateCheckpoint(const std::string& directory, CheckpointInfo* info) {
    if (info) *info = {};
    if (directory.empty() || directory.find('\0') != std::string::npos)
        return Status::InvalidArgument("invalid checkpoint destination");
    try {
        std::error_code error;
        if (storage::fs::exists(directory, error)) return Status::InvalidArgument("checkpoint destination already exists");
        if (error) return Status::FromError(error);
        CheckpointImage image; std::function<void(const char*)> hook;
        const auto status = CaptureCheckpointImage(&image, &hook);
        return status.ok() ? image.Write(directory, info, hook) : status;
    } catch (const std::bad_alloc&) { return Status::Busy("checkpoint allocation failed"); }
      catch (const std::system_error& error) { return Status::FromError(error.code()); }
}
Status DB::CaptureCheckpointImage(CheckpointImage* image, std::function<void(const char*)>* hook) {
    try {
        {
            struct Owner {
                Impl& db; TransactionLockManager::OwnerId id = 0;
                ~Owner() { if (id) { db.transaction_locks.Release(id); } }
            } owner{*impl_};
            {
                std::unique_lock<FamilyMutex> lock(impl_->families, std::defer_lock);
                auto status = impl_->LockAdministrative(lock);
                if (status.ok()) status = impl_->Writable();
                if (!status.ok()) return status;
                owner.id = impl_->transaction_locks.Register();
                if (!owner.id) return Status::ShutdownInProgress("checkpoint lock owner unavailable");
                impl_->key_access_enabled = true;
            }
            std::shared_lock<FamilyMutex> lock(impl_->families);
            // All current/future canonical family prefixes are below byte2.
            const TransactionLockManager::Request all{Slice("", 0), Slice("\2", 1), true};
            Impl::KeyAccessGuard guard(*impl_, &all, 1, 1000, false, lock, owner.id);
            if (!guard.status.ok()) return guard.status;
            auto status = impl_->Writable(); if (!status.ok()) return status;
            status = impl_->engine->CaptureCheckpoint(image);
            if (!status.ok()) return status;
            *hook = impl_->checkpoint_test_hook;
        }
        return {};
    } catch (const std::bad_alloc&) { return Status::Busy("checkpoint allocation failed"); }
      catch (const std::system_error& error) { return Status::FromError(error.code()); }
}
Status DB::IngestExternalFile(const std::string& directory, const IngestOptions& options) {
    return IngestExternalFile(default_, directory, options);
}
Status DB::IngestExternalFile(const ColumnFamilyHandle& family, const std::string& directory,
                              const IngestOptions& options) {
    if (options.lock_timeout_ms < 0) return Status::InvalidArgument("negative ingest lock timeout");
    try {
        std::unique_ptr<PreparedExternalRun> prepared;
        {
            std::shared_lock<FamilyMutex> lock(impl_->families);
            auto status = impl_->Family(family, family.owner_);
            if (status.ok()) status = impl_->Writable();
            if (!status.ok()) return status;
            status = impl_->engine->PrepareExternalFile(directory, family.id(), impl_->Ttl(family.id()), &prepared);
            if (!status.ok()) return status;
        }
        if (prepared->manifest.info.point_records == 0 && prepared->manifest.info.range_tombstones == 0) return {};
        // Drain writers which could bypass pessimistic locks, then enable one
        // temporary owner for the verified import hull. This adds no lock per
        // imported key; unrelated keys in the same family remain independent.
        struct Owner {
            Impl& db; TransactionLockManager::OwnerId id = 0;
            ~Owner() { if (id) { db.transaction_locks.Release(id); } }
        } owner{*impl_};
        {
            std::unique_lock<FamilyMutex> lock(impl_->families, std::defer_lock);
            auto status = impl_->LockAdministrative(lock);
            if (!status.ok()) return status;
            status = impl_->Family(family, family.owner_);
            if (status.ok()) status = impl_->Writable();
            if (!status.ok()) return status;
            owner.id = impl_->transaction_locks.Register();
            if (!owner.id) return Status::ShutdownInProgress("ingest lock owner unavailable");
            impl_->key_access_enabled = true;
        }
        const TransactionLockManager::Request request{
            prepared->affected_begin, prepared->affected_end, true};
        std::shared_lock<FamilyMutex> lock(impl_->families);
        Impl::KeyAccessGuard guard(*impl_, &request, 1, options.lock_timeout_ms, options.no_wait, lock, owner.id);
        if (!guard.status.ok()) return guard.status;
        auto status = impl_->Family(family, family.owner_);
        if (status.ok()) status = impl_->Writable();
        if (!status.ok()) return status;
        status = impl_->engine->IngestExternalFile(*prepared);
        if (status.code() == Status::Code::kIncomplete)
            impl_->ingest_recovery_required.store(true, std::memory_order_release);
        if (status.ok()) impl_->write_epoch.fetch_add(1, std::memory_order_release);
        return status;
    } catch (const std::bad_alloc&) { return Status::Busy("external ingest allocation failed"); }
      catch (const std::system_error& error) { return Status::FromError(error.code()); }
}
Status DB::GetApproximateSize(const ColumnFamilyHandle& family, Slice begin, Slice end,
                              uint64_t* bytes) {
    if (!bytes) return Status::InvalidArgument("null size output");
    *bytes = 0;
    if (!begin.valid() || !end.valid() || begin.compare(end) >= 0)
        return Status::InvalidArgument("invalid size range");
    std::shared_lock<FamilyMutex> lock(impl_->families);
    auto status = impl_->Ready();
    if (status.ok()) status = impl_->Family(family, family.owner_);
    if (!status.ok()) return status;
    try {
        std::string first, last;
        status = EncodeKey(family.id(), begin, &first);
        if (status.ok()) status = EncodeKey(family.id(), end, &last);
        if (!status.ok()) return status;
        *bytes = impl_->engine->ApproximateDiskBytes(std::vector<uint8_t>(first.begin(), first.end()),
                                                     std::vector<uint8_t>(last.begin(), last.end()));
        return Status::OK();
    } catch (const std::bad_alloc&) { return Status::Busy("size estimate allocation failed"); }
}
Status DB::ExportRange(const ColumnFamilyHandle& family, Slice begin, Slice end,
                       const std::string& directory, const ExportRangeOptions& options,
                       ExternalFileInfo* info) {
    if (!begin.valid() || !end.valid() || begin.compare(end) >= 0)
        return Status::InvalidArgument("invalid export range");
    try {
        SstFileOptions file;
        std::vector<std::string> bounds{begin.ToString()};
        {
            // Checks and lane planning only; iterators take their own leases.
            std::shared_lock<FamilyMutex> lock(impl_->families);
            auto status = impl_->Ready();
            if (status.ok()) status = impl_->Family(family, family.owner_);
            if (!status.ok()) return status;
            if (impl_->Ttl(family.id()))
                return Status::NotSupported("range export from TTL families");
            file.column_family_id = options.destination_family_id.value_or(family.id());
            // One lane per SST's worth (64 MiB) of data on disk, up to one per
            // hardware thread, split at the range's own chunk separators.
            std::string first, last;
            status = EncodeKey(family.id(), begin, &first);
            if (status.ok()) status = EncodeKey(family.id(), end, &last);
            if (!status.ok()) return status;
            const std::vector<uint8_t> lower(first.begin(), first.end()), upper(last.begin(), last.end());
            const uint64_t bytes = impl_->engine->ApproximateDiskBytes(lower, upper);
            const size_t lanes = static_cast<size_t>(std::clamp<uint64_t>(bytes / (uint64_t{64} << 20), 1,
                std::max(1u, std::thread::hardware_concurrency())));
            const auto prefix = ColumnFamilyRegistry::Prefix(family.id());
            for (const auto& split : impl_->engine->RangeSplitPoints(lower, upper, lanes)) {
                if (split.size() <= prefix.size() || !std::equal(prefix.begin(), prefix.end(), split.begin())) continue;
                std::string key(split.begin() + prefix.size(), split.end());
                if (Slice(key).compare(bounds.back()) > 0 && Slice(key).compare(end) < 0) bounds.push_back(std::move(key));
            }
        }
        bounds.push_back(end.ToString());
        const Snapshot snapshot = options.snapshot ? options.snapshot : GetSnapshot();
        struct Lane { std::unique_ptr<Iterator> iterator; bool started = false; };
        std::vector<Lane> lanes(bounds.size() - 1);
        std::vector<SstFileWriter::Source> sources;
        for (size_t i = 0; i < lanes.size(); ++i) {
            ReadOptions read; read.snapshot = snapshot;
            read.iterate_lower_bound = Slice(bounds[i]); read.iterate_upper_bound = Slice(bounds[i + 1]);
            lanes[i].iterator = NewIterator(read, family);
            lanes[i].iterator->SeekToFirst();
            // The writer borrows each key and value until its next call, so
            // the iterator advances only when the next record is requested.
            sources.push_back([&lane = lanes[i]](SstFileWriter::Record* record, bool* done) {
                if (lane.started) lane.iterator->Next();
                lane.started = true;
                if (!lane.iterator->Valid()) { *done = true; return lane.iterator->status(); }
                record->type = SstFileWriter::Record::Type::kPut;
                record->key = lane.iterator->key(); record->value = lane.iterator->value();
                return Status{};
            });
        }
        return SstFileWriter::WriteParallel(file, directory, sources, info);
    } catch (const std::bad_alloc&) { return Status::Busy("range export allocation failed"); }
      catch (const std::system_error& error) { return Status::FromError(error.code()); }
}
void DB::BeginShutdown() noexcept {
    // Reject new calls and wake a refused I/O before waiting for an active
    // writer's family lease or a completion barrier's cold lifetime guard.
    // Physical retirement begins only after both owner classes have drained.
    impl_->close_requested.store(true, std::memory_order_release);
    impl_->engine->shutdown_io_.BeginClose();
}
Status DB::Close() {
    BeginShutdown();
    std::unique_lock<FamilyMutex> lock(impl_->families);
    if (impl_->closed) return impl_->close_status;
    impl_->closed = true;
    impl_->transaction_locks.Close();
    // A barrier either registered under shared families before this exclusive
    // acquisition, or observes close_requested and never registers. Its exit
    // only needs cold_mutex, so holding families here cannot prevent its drain.
    // Concurrent Close calls remain serialized until final status is recorded.
    impl_->families.Context().NotifyForTesting("close-waiting-cold");
    {
        std::unique_lock<std::mutex> cold(impl_->cold_mutex);
        impl_->cold_changed.wait(cold, [&] { return impl_->cold_operations == 0; });
    }
    try { impl_->engine->Shutdown(); }
    catch (const std::system_error& error) { impl_->close_status = Status::FromError(error.code()); }
    return impl_->close_status;
}
Status DB::CompactRange(std::optional<Slice> begin, std::optional<Slice> end) {
    return CompactRange(default_, begin, end);
}
Status DB::CompactRange(const ColumnFamilyHandle& family, std::optional<Slice> begin,
                        std::optional<Slice> end) {
    std::shared_lock<FamilyMutex> lock(impl_->families);
    auto status = impl_->Family(family, family.owner_);
    if (status.ok()) status = impl_->Writable();
    if (!status.ok()) return status;
    if ((begin && !begin->valid()) || (end && !end->valid()))
        return Status::InvalidArgument("invalid compaction bound");
    if (begin && end && begin->compare(*end) > 0)
        return Status::InvalidArgument("compaction bounds are reversed");
    std::string lower = ColumnFamilyRegistry::Prefix(family.id());
    std::string upper = ColumnFamilyRegistry::Limit(family.id());
    if (begin) status = EncodeKey(family.id(), *begin, &lower);
    if (status.ok() && end) status = EncodeKey(family.id(), *end, &upper);
    if (!status.ok()) return status;
    return impl_->engine->CompactRange(Slice(lower), Slice(upper));
}
bool DB::GetIntProperty(Slice name, uint64_t* value) const {
    std::shared_lock<FamilyMutex> lock(impl_->families);
    if (!value || !name.valid() || impl_->closed) return false;
    if (name.compare("axiom.next-column-family-id") == 0) { *value = impl_->registry.next_id; return true; }
    if (name.compare("axiom.read-only-error") == 0) {
        if (!impl_->engine->GetIntProperty(name, value)) return false;
        if (!impl_->registry_error.ok() || impl_->ingest_recovery_required.load(std::memory_order_acquire)) *value = 1;
        return true;
    }
    if (name.compare("axiom.num-transactions") == 0) { *value = impl_->transactions.load(); return true; }
    if (name.compare("axiom.compaction-quiescent") == 0) {
        // A snapshot of naturally eligible/in-flight maintenance. Callers that
        // need a completion endpoint must stop writers and finish Flush first.
        *value = impl_->engine->CompactionQuiescent(); return true;
    }
    if (name.compare("axiom.compaction-filter-refusals") == 0) { *value = impl_->compaction_filters->Refusals(); return true; }
    if (name.compare("axiom.transaction-locks") == 0) {
        const auto stats = impl_->transaction_locks.GetStats(); *value = stats.keys + stats.ranges; return true;
    }
    if (name.compare("axiom.transaction-lock-waiters") == 0) { *value = impl_->transaction_locks.GetStats().waiters; return true; }
    return !impl_->closed && impl_->engine->GetIntProperty(name, value);
}

bool DB::GetProperty(Slice name, std::string* value) const {
    if (!value || !name.valid()) return false;
    std::shared_lock<FamilyMutex> lock(impl_->families);
    if (impl_->closed) return false;
    if (name.compare("axiom.runs-per-tier") == 0) {
        *value = nlohmann::json(impl_->engine->RunsPerTier()).dump(); return true;
    }
    if (name.compare("axiom.read-service") == 0) {
        const auto reads = impl_->engine->GetReadStats();
        const auto scans = impl_->engine->GetScanStats();
        nlohmann::json service{{"get_device_ops", reads.device_ops}, {"get_device_ns", reads.device_ns},
            {"scan_device_ops", scans.device_ops}, {"scan_device_ns", scans.device_ns}};
        if (!impl_->options.disable_wal) {
            const auto& engine = *impl_->engine;
            const auto sync = engine.GetWalSyncTotals();
            const auto pipeline = WAL::GetWritePipelineTotals();
            service["wal"] = {{"requests", sync.requests}, {"completions", sync.completions},
                {"errors", sync.errors}, {"busy", sync.busy},
                {"enqueued_cells", engine.wal_ring_enq_.position.load(std::memory_order_relaxed)},
                {"requested_cells", engine.wal_sync_wanted_.load(std::memory_order_relaxed)},
                {"durable_cells", engine.wal_durable_before_.load(std::memory_order_relaxed)},
                {"covered_before", engine.wal_covered_before_.load(std::memory_order_relaxed)},
                {"submitted_blocks", pipeline.submitted_blocks}, {"completed_blocks", pipeline.completed_blocks},
                {"peak_active_writers", pipeline.peak_active_writers}, {"pipeline_errors", pipeline.errors}};
        }
        *value = service.dump();
        return true;
    }
    if (name.compare("axiom.stats") != 0) return false;
    const auto& engine = *impl_->engine;
    const auto memory = engine.GetTRLMap()->GetMemoryBreakdown();
    const auto reads = engine.GetReadStats();
    const auto scans = engine.GetScanStats();
    const auto files = engine.GetObsoleteFileStats();
    const auto pool = engine.GetStorageStats();
    uint64_t snapshots = 0; engine.GetIntProperty("axiom.num-snapshots", &snapshots);
    const uint64_t bytes = memory.buffer_cap_bytes + memory.table_bytes + memory.seg_slack_bytes + memory.lock_bytes;
    const uint64_t entries = memory.entries - std::min(memory.entries, memory.duplicate_entries);
    nlohmann::json stats{{"snapshots", snapshots}, {"routing_bytes_without_fences", bytes},
        {"physical_route_entries", memory.entries}, {"duplicate_route_entries", memory.duplicate_entries},
        {"migration_flips_during_walk", memory.mig_flips_walk}, {"gets", reads.gets},
        {"probes", reads.bucket_probes}, {"false_probes", reads.probe_fp}, {"stale_probes", reads.probe_stale},
        {"page_reads", reads.page_reads}, {"scan_waves", scans.waves}, {"scan_runs_consulted", scans.runs_consulted},
        {"get_device_ops", reads.device_ops}, {"get_device_ns", reads.device_ns},
        {"scan_device_ops", scans.device_ops}, {"scan_device_ns", scans.device_ns},
        {"scan_calls", scans.scans}, {"scan_memtable_tail_records", scans.memtable_tail_records},
        {"scan_memtable_index_builds", scans.memtable_index_builds},
        {"scan_pages_read", scans.pages_read}, {"scan_pages_decoded", scans.pages_decoded},
        {"obsolete_file_bytes", files.bytes}, {"reclamation_errors", files.reclamation_errors},
        {"runs_per_tier", engine.RunsPerTier()}};
    if (entries && memory.mig_flips_walk == 0) stats["routing_bpe_without_fences"] = 8.0 * bytes / entries;
    if (pool.capacity_bytes) {
        stats["pool_allocated_bytes"] = pool.allocated_bytes;
        stats["pool_peak_allocated_bytes"] = pool.peak_allocated_bytes;
        stats["pool_peak_occupied_bytes"] = pool.peak_occupied_bytes;
        stats["pool_retired_pinned_bytes"] = pool.retired_pinned_bytes;
    }
    *value = stats.dump(); return true;
}

struct Transaction::Impl {
    std::shared_ptr<DB::Impl> db;
    ColumnFamilyHandle default_family;
    WriteOptions write_options;
    TransactionOptions options;
    Snapshot snapshot;
    uint64_t epoch = 0;
    bool registered = false, done = false, read_range = false;
    TransactionLockManager::OwnerId pessimistic_owner = 0;
    TransactionWriteSet writes;
    std::set<std::string, std::less<>> reads, for_update;
    struct EmptyRange { std::string first, end; std::optional<std::string> restored_key; };
    std::vector<EmptyRange> empty_ranges;
    // Batched TrackForUpdate keys and PutUntracked writes, each encoded back
    // to back in one buffer: offsets survive growth.
    std::string tracked_bytes;
    std::vector<std::pair<size_t, size_t>> tracked;
    struct Untracked { size_t key, key_size, value_size; };
    std::string untracked_bytes;
    std::vector<Untracked> untracked;
    std::vector<uint32_t> untracked_families;
    struct SavePoint { TransactionWriteSet writes; size_t empty_ranges, untracked, untracked_bytes; };
    std::vector<SavePoint> savepoints;
    ~Impl() { Finish(); }
    Status Ready() const {
        return done ? Status::Aborted("transaction has ended") : db->Ready();
    }
    bool RangeRequired(const EmptyRange& range) const {
        if (!range.restored_key) return true;
        const auto restored = writes.Find(*range.restored_key);
        // A final Put publishes the parent in this same atomic batch. Its
        // ordinary write ownership/validation is required even when the child
        // range no longer is. No committed-view read can waive this predicate.
        return !restored || restored->type != RecordType::kPut;
    }
    void Finish() {
        done = true;
        writes.Clear(); reads.clear(); for_update.clear(); empty_ranges.clear(); savepoints.clear(); snapshot = {};
        tracked_bytes = {}; tracked = {}; untracked_bytes = {}; untracked = {}; untracked_families = {};
        if (pessimistic_owner) { db->transaction_locks.Release(pessimistic_owner); pessimistic_owner = 0; }
        if (registered) {
            db->transactions.fetch_sub(1, std::memory_order_release);
            registered = false;
        }
    }
    Status CheckFamily(Slice encoded) const {
        uint32_t id; size_t length;
        const auto status = ColumnFamilyRegistry::DecodePrefix(encoded, &id, &length);
        if (!status.ok()) return status;
        const auto* family = db->registry.Find(id);
        return family && family->state == ColumnFamilyRegistry::State::kLive ? Status::OK() :
            Status::InvalidArgument("transaction refers to a dropped column family");
    }
    Status ReadValue(Slice encoded, const TransactionWriteSet::Value& pending, std::vector<uint8_t>* value) const {
        if (IsDeletion(pending.type)) return Status::NotFound();
        if (pending.type == RecordType::kPut) {
            value->assign(pending.bytes.begin(), pending.bytes.end()); return {};
        }
        Slice user_key;
        const auto operation = db->merge_operators->Lookup(encoded, &user_key);
        if (!operation) return Status::Corruption("transaction merge binding is missing");
        std::vector<uint8_t> base;
        const auto status = db->engine->Get(ReadOptions{snapshot}, encoded, &base);
        if (!status.ok() && !status.IsNotFound()) return status;
        MergeAccumulator operands(*operation, user_key);
        const auto added = operands.AddOlder(pending.bytes);
        if (!added.ok()) return added;
        const Slice bytes(base.data(), base.size());
        return operands.Resolve(status.ok() ? &bytes : nullptr, value);
    }
};

Transaction::Transaction(std::unique_ptr<Impl> implementation) : impl_(std::move(implementation)) {}
Transaction::~Transaction() = default;

Status DB::BeginTransaction(const WriteOptions& writes, const TransactionOptions& options,
                            std::unique_ptr<Transaction>* transaction) {
    if (!transaction || options.lock_timeout_ms < 0 || writes.lock_timeout_ms < 0 ||
        (options.mode != TransactionOptions::Mode::kOptimistic && options.mode != TransactionOptions::Mode::kPessimistic))
        return Status::InvalidArgument("invalid transaction output or options");
    std::shared_lock<FamilyMutex> lock(impl_->families);
    if (!impl_->key_access_enabled) {
        lock.unlock();
        if (impl_->transaction_activation_test_hook) impl_->transaction_activation_test_hook(false);
        // Several first callers can observe false before any one drains old
        // writers. Only one may queue for exclusive family ownership: losing
        // callers must wait outside the reader/writer lock, then share the
        // completed activation. Otherwise ordinary transaction readers can
        // starve their redundant exclusive requests for the entire workload.
        std::call_once(impl_->transaction_activation, [&] {
            std::unique_lock<FamilyMutex> activate(impl_->families);
            impl_->key_access_enabled = true;
            if (impl_->transaction_activation_test_hook) impl_->transaction_activation_test_hook(true);
        });
        lock.lock();
    }
    auto status = impl_->Ready();
    if (!status.ok()) return status;
    if (writes.sync && impl_->options.disable_wal)
        return Status::InvalidArgument("sync requires WAL enabled");
    try {
        auto state = std::make_unique<Transaction::Impl>();
        state->db = impl_; state->default_family = default_;
        state->write_options = writes; state->options = options;
        if (options.mode == TransactionOptions::Mode::kPessimistic) {
            state->pessimistic_owner = impl_->transaction_locks.Register();
            if (!state->pessimistic_owner) return Status::Busy("transaction lock owners exhausted");
        }
        // Capture the conservative predicate epoch before the snapshot. A
        // concurrent mutation between these observations may cause a retry,
        // but can never become an invisible accepted phantom.
        state->epoch = impl_->write_epoch.load(std::memory_order_acquire);
        state->snapshot = impl_->engine->GetSnapshot();
        auto result = std::unique_ptr<Transaction>(new Transaction(std::move(state)));
        impl_->transactions.fetch_add(1, std::memory_order_release);
        result->impl_->registered = true;
        *transaction = std::move(result);
        return Status::OK();
    } catch (const std::bad_alloc&) { return Status::Busy("transaction allocation failed"); }
    catch (const std::system_error& error) { return Status::FromError(error.code()); }
}

void DB::SetTransactionValidationTestHook(std::function<void()> hook) {
    std::unique_lock<FamilyMutex> lock(impl_->families);
    impl_->transaction_validation_test_hook = std::move(hook);
}

void DB::SetWalDurabilityTestHooks(std::function<void()> before_sync,
                                 std::function<void()> before_coverage) {
    // Tests install these before starting writes, and retain them until close.
    impl_->engine->wal_before_sync_test_hook_ = std::move(before_sync);
    impl_->engine->wal_before_coverage_test_hook_ = std::move(before_coverage);
}
void DB::SetTransactionActivationTestHook(std::function<void(bool)> hook) {
    std::unique_lock<FamilyMutex> lock(impl_->families);
    impl_->transaction_activation_test_hook = std::move(hook);
}
void DB::SetIngestTestHook(std::function<void(const char*)> hook) {
    std::unique_lock<FamilyMutex> lock(impl_->families);
    impl_->engine->ingest_test_hook_ = std::move(hook);
}
void DB::SetPointBatchPublicationTestHook(std::function<void(uint64_t)> hook) {
    std::unique_lock<FamilyMutex> lock(impl_->families);
    impl_->engine->point_batch_publication_test_hook_ = std::move(hook);
}
void DB::SetCheckpointTestHook(std::function<void(const char*)> hook) {
    std::unique_lock<FamilyMutex> lock(impl_->families);
    impl_->checkpoint_test_hook = std::move(hook);
}
void DB::SetShutdownIoTestHook(int (*hook)(void*, const char*), void* argument) {
    std::unique_lock<FamilyMutex> lock(impl_->families);
    impl_->engine->shutdown_io_.SetTestFault(hook, argument);
}
Database* DB::NativeForTesting() { return impl_->engine.get(); }

Status Transaction::Buffer(const ColumnFamilyHandle& family, Slice key, Slice value, WriteKind kind) {
    if (!value.valid() || value.size() > UINT32_MAX) return Status::InvalidArgument("invalid transaction value");
    std::shared_lock<FamilyMutex> lock(impl_->db->families);
    auto status = impl_->Ready();
    if (status.ok()) status = impl_->db->Writable();
    if (status.ok()) status = impl_->db->Family(family, family.owner_);
    std::string encoded;
    if (status.ok()) status = EncodeKey(family.id(), key, &encoded);
    if (!status.ok()) return status;
    const auto operation = kind == WriteKind::kMerge ? impl_->db->merge_operators->Lookup(encoded) : nullptr;
    if (kind == WriteKind::kMerge && !operation)
        return Status::NotSupported("no merge operator registered for this family");
    try {
        if (impl_->pessimistic_owner) {
            const TransactionLockManager::Request request{encoded, {}, false};
            DB::Impl::KeyAccessGuard guard(*impl_->db, &request, 1, impl_->options.lock_timeout_ms,
                impl_->write_options.no_slowdown, lock, impl_->pessimistic_owner);
            if (!guard.status.ok()) {
                if (guard.status.code() == Status::Code::kAborted) impl_->Finish();
                return guard.status;
            }
            status = impl_->db->Family(family, family.owner_);
            if (status.ok()) status = impl_->db->Writable();
            if (!status.ok()) return status;
        }
        if (kind == WriteKind::kInsert) {
            // Use the existing snapshot-aware memory/TRLMap lookup. Encode the
            // key and acquire ownership once, then stage the same key below.
            // The writes set itself protects successful absence decisions at
            // Commit, including races with inserts after this snapshot.
            std::vector<uint8_t> previous;
            const auto found = impl_->writes.Find(encoded);
            status = found ? impl_->ReadValue(encoded, *found, &previous) :
                impl_->db->engine->Get(ReadOptions{impl_->snapshot}, encoded, &previous);
            if (status.ok()) status = impl_->db->Unwrap(family.id(), impl_->snapshot, &previous);
            if (status.ok()) {
                impl_->for_update.insert(encoded);
                return Status::InvalidArgument("primary-key constraint");
            }
            if (!status.IsNotFound()) return status;
            // RollbackToSavePoint may remove the write that normally validates
            // this absence decision. Keep GetForUpdate's retained dependency
            // whenever an enclosing savepoint can discard the insertion.
            if (!impl_->savepoints.empty()) impl_->for_update.insert(encoded);
        }
        auto pending_type = kind == WriteKind::kDelete ? RecordType::kDelete :
            kind == WriteKind::kMerge ? RecordType::kMerge : RecordType::kPut;
        std::vector<uint8_t> ttl_value;
        if (kind != WriteKind::kDelete && impl_->db->Ttl(family.id())) {
            // Private writes share the transaction's captured time. Commit
            // stamps their expiry once, so a long transaction does not spend
            // its writes' TTL before those writes become visible.
            status = TtlValue::Write(value, impl_->snapshot.read_time_micros(),
                                    impl_->db->Ttl(family.id()), &ttl_value);
            if (!status.ok()) return status;
            value = {ttl_value.data(), ttl_value.size()};
        }
        std::string merged;
        if (kind == WriteKind::kDelete) value = {};
        if (kind == WriteKind::kMerge) {
            const auto existing = impl_->writes.Find(encoded);
            if (existing) {
                MergeAccumulator operands(*operation, key);
                status = operands.AddOlder(value);
                if (!status.ok()) return status;
                if (existing->type == RecordType::kMerge) {
                    status = operands.AddOlder(existing->bytes);
                    if (!status.ok()) return status;
                    merged = operands.operand().ToString();
                    value = merged;
                } else {
                    const Slice base(existing->bytes);
                    std::vector<uint8_t> resolved;
                    status = operands.Resolve(IsDeletion(existing->type) ? nullptr : &base, &resolved);
                    if (!status.ok()) return status;
                    pending_type = RecordType::kPut;
                    merged.assign(resolved.begin(), resolved.end());
                    value = merged;
                }
            }
        }
        impl_->writes.Set(encoded, pending_type, value.view());
        return Status::OK();
    } catch (const std::bad_alloc&) { return Status::Busy("transaction write allocation failed"); }
    catch (const std::system_error& error) { return Status::FromError(error.code()); }
}
Status Transaction::Put(Slice key, Slice value) { return Put(impl_->default_family, key, value); }
Status Transaction::Put(const ColumnFamilyHandle& family, Slice key, Slice value) { return Buffer(family, key, value, WriteKind::kPut); }
Status Transaction::Insert(Slice key, Slice value) { return Insert(impl_->default_family, key, value); }
Status Transaction::Insert(const ColumnFamilyHandle& family, Slice key, Slice value) { return Buffer(family, key, value, WriteKind::kInsert); }
Status Transaction::Merge(Slice key, Slice operand) { return Merge(impl_->default_family, key, operand); }
Status Transaction::Merge(const ColumnFamilyHandle& family, Slice key, Slice operand) { return Buffer(family, key, operand, WriteKind::kMerge); }
Status Transaction::Delete(Slice key) { return Delete(impl_->default_family, key); }
Status Transaction::Delete(const ColumnFamilyHandle& family, Slice key) { return Buffer(family, key, {}, WriteKind::kDelete); }

Status Transaction::Read(const ColumnFamilyHandle& family, Slice key, std::vector<uint8_t>* value, bool for_update,
                         bool track_only) {
    if (!value && !track_only) return Status::InvalidArgument("null transaction value output");
    if (value) value->clear();
    std::shared_lock<FamilyMutex> lock(impl_->db->families);
    auto status = impl_->Ready();
    if (status.ok()) status = impl_->db->Family(family, family.owner_);
    std::string encoded;
    if (status.ok()) status = EncodeKey(family.id(), key, &encoded);
    if (!status.ok()) return status;
    try {
        if (for_update && impl_->pessimistic_owner) {
            const TransactionLockManager::Request request{encoded, {}, false};
            DB::Impl::KeyAccessGuard guard(*impl_->db, &request, 1, impl_->options.lock_timeout_ms,
                impl_->write_options.no_slowdown, lock, impl_->pessimistic_owner);
            if (!guard.status.ok()) {
                if (guard.status.code() == Status::Code::kAborted) impl_->Finish();
                return guard.status;
            }
            status = impl_->db->Family(family, family.owner_);
            if (!status.ok()) return status;
        }
        if (for_update) impl_->for_update.insert(encoded);
        if (impl_->options.serializable) impl_->reads.insert(encoded);
        if (track_only) return Status::OK();
        const auto found = impl_->writes.Find(encoded);
        status = found ? impl_->ReadValue(encoded, *found, value) :
            impl_->db->engine->Get(ReadOptions{impl_->snapshot}, encoded, value);
        if (status.ok()) status = impl_->db->Unwrap(family.id(), impl_->snapshot, value);
        return status;
    } catch (const std::bad_alloc&) { return Status::Busy("transaction read allocation failed"); }
    catch (const std::system_error& error) { return Status::FromError(error.code()); }
}
Status Transaction::TrackForUpdate(const ColumnFamilyHandle& family, const Slice* keys, size_t count) {
    if (count && !keys) return Status::InvalidArgument("invalid tracked keys");
    std::shared_lock<FamilyMutex> lock(impl_->db->families);
    auto status = impl_->Ready();
    if (status.ok()) status = impl_->db->Family(family, family.owner_);
    if (!status.ok()) return status;
    try {
        const auto prefix = ColumnFamilyRegistry::Prefix(family.id());
        size_t bytes = 0;
        for (size_t i = 0; i < count; ++i) {
            if (!keys[i].valid() || keys[i].size() > UINT32_MAX - prefix.size())
                return Status::InvalidArgument("invalid tracked key");
            bytes += prefix.size() + keys[i].size();
        }
        // Reserve first: allocation failure leaves every earlier key unchanged.
        const size_t first = impl_->tracked.size(), offset = impl_->tracked_bytes.size();
        impl_->tracked.reserve(first + count);
        impl_->tracked_bytes.reserve(offset + bytes);
        for (size_t i = 0; i < count; ++i) {
            impl_->tracked.emplace_back(impl_->tracked_bytes.size(), prefix.size() + keys[i].size());
            impl_->tracked_bytes += prefix;
            impl_->tracked_bytes.append(keys[i].data(), keys[i].size());
        }
        if (impl_->pessimistic_owner && count) {
            std::vector<TransactionLockManager::Request> requests;
            requests.reserve(count);
            for (size_t i = first; i < impl_->tracked.size(); ++i)
                requests.push_back({std::string_view(impl_->tracked_bytes).substr(
                    impl_->tracked[i].first, impl_->tracked[i].second), {}, false});
            DB::Impl::KeyAccessGuard guard(*impl_->db, requests.data(), requests.size(), impl_->options.lock_timeout_ms,
                impl_->write_options.no_slowdown, lock, impl_->pessimistic_owner);
            status = guard.status;
            if (status.ok()) status = impl_->db->Family(family, family.owner_);
            if (!status.ok()) {
                impl_->tracked.resize(first); impl_->tracked_bytes.resize(offset);
                if (status.code() == Status::Code::kAborted) impl_->Finish();
                return status;
            }
        }
        return Status::OK();
    } catch (const std::bad_alloc&) { return Status::Busy("transaction read allocation failed"); }
    catch (const std::system_error& error) { return Status::FromError(error.code()); }
}
Status Transaction::PutUntracked(const ColumnFamilyHandle& family, const Slice* keys, const Slice* values, size_t count) {
    if (count && (!keys || !values)) return Status::InvalidArgument("invalid untracked writes");
    std::shared_lock<FamilyMutex> lock(impl_->db->families);
    auto status = impl_->Ready();
    if (status.ok()) status = impl_->db->Writable();
    if (status.ok()) status = impl_->db->Family(family, family.owner_);
    if (!status.ok()) return status;
    if (impl_->db->Ttl(family.id())) return Status::NotSupported("untracked writes on TTL families");
    try {
        const auto prefix = ColumnFamilyRegistry::Prefix(family.id());
        size_t bytes = 0;
        for (size_t i = 0; i < count; ++i) {
            if (!keys[i].valid() || !values[i].valid() || values[i].size() > UINT32_MAX ||
                keys[i].size() > UINT32_MAX - prefix.size())
                return Status::InvalidArgument("invalid untracked write");
            bytes += prefix.size() + keys[i].size() + values[i].size();
        }
        // Reserve first: allocation failure leaves every earlier write unchanged.
        impl_->untracked.reserve(impl_->untracked.size() + count);
        impl_->untracked_bytes.reserve(impl_->untracked_bytes.size() + bytes);
        if (std::find(impl_->untracked_families.begin(), impl_->untracked_families.end(), family.id()) ==
            impl_->untracked_families.end()) impl_->untracked_families.push_back(family.id());
        for (size_t i = 0; i < count; ++i) {
            const size_t at = impl_->untracked_bytes.size();
            impl_->untracked_bytes += prefix;
            impl_->untracked_bytes.append(keys[i].data(), keys[i].size());
            impl_->untracked_bytes.append(values[i].data(), values[i].size());
            impl_->untracked.push_back({at, prefix.size() + keys[i].size(), values[i].size()});
        }
        return Status::OK();
    } catch (const std::bad_alloc&) { return Status::Busy("transaction write allocation failed"); }
}

Status Transaction::Get(Slice key, std::vector<uint8_t>* value) { return Get(impl_->default_family, key, value); }
Status Transaction::Get(const ColumnFamilyHandle& family, Slice key, std::vector<uint8_t>* value) { return Read(family, key, value, false); }
Status Transaction::GetForUpdate(Slice key, std::vector<uint8_t>* value) { return GetForUpdate(impl_->default_family, key, value); }
Status Transaction::GetForUpdate(const ColumnFamilyHandle& family, Slice key, std::vector<uint8_t>* value) { return Read(family, key, value, true); }
Status Transaction::TrackForUpdate(const ColumnFamilyHandle& family, Slice key) { return Read(family, key, nullptr, true, true); }

Status Transaction::MultiGet(const Slice* keys, size_t count,
                             std::vector<uint8_t>* values, Status* statuses) {
    return MultiGet(nullptr, keys, count, values, statuses);
}
Status Transaction::MultiGet(const ColumnFamilyHandle* const* families,
                             const Slice* keys, size_t count,
                             std::vector<uint8_t>* values, Status* statuses) {
    return ReadMany(families, keys, count, values, statuses, false);
}
Status Transaction::MultiGetForUpdate(const Slice* keys, size_t count,
                                      std::vector<uint8_t>* values, Status* statuses) {
    return MultiGetForUpdate(nullptr, keys, count, values, statuses);
}
Status Transaction::MultiGetForUpdate(const ColumnFamilyHandle* const* families,
                                      const Slice* keys, size_t count,
                                      std::vector<uint8_t>* values, Status* statuses) {
    return ReadMany(families, keys, count, values, statuses, true);
}
Status Transaction::ReadMany(const ColumnFamilyHandle* const* families,
                             const Slice* keys, size_t count,
                             std::vector<uint8_t>* values, Status* statuses, bool for_update) {
    AXIOM_READ_STAGE_SCOPE(api_stage, ApiSetup);
    if (count == 0) return Status::OK();
    if (!keys || !values || !statuses) return Status::InvalidArgument("null transaction MultiGet array");
    const auto fail = [&](Status status) {
        for (size_t i = 0; i < count; ++i) { values[i].clear(); statuses[i] = status; }
        return status;
    };
    try {
        // As in Get, hold family/DB lifetime across the read. The transaction
        // snapshot fixes versions. Update reads retain the same validation and
        // pessimistic key ownership as GetForUpdate; ordinary serializable
        // reads retain Get's validation, including observed absence.
        std::shared_lock<FamilyMutex> lock(impl_->db->families);
        const auto ready = impl_->Ready();
        if (!ready.ok()) return fail(ready);
        constexpr size_t window = UringRead::BatchWindow();
        // Pessimistic update acquisition can release the DB lifetime lock while
        // waiting. It must stay outside a submitted read's CPU callback. All
        // other preparation retains that lock and uses no I/O or user merge.
        if (!for_update || !impl_->pessimistic_owner) {
            struct EncodedWindow {
                std::array<std::string, window> encoded;
                std::array<Status, window> validation;
                std::array<std::optional<TransactionWriteSet::Value>, window> pending{};
            } first;
            std::unique_ptr<EncodedWindow> next;
            if (count > window) next = std::make_unique<EncodedWindow>();
            auto prepare = [&](size_t begin, size_t n, Slice* internal) {
                AXIOM_READ_STAGE_SCOPE(encode_stage, KeyEncoding);
                auto& batch = (begin / window) % 2 ? *next : first;
                for (size_t i = 0; i < n; ++i) {
                    const auto* family = families ? families[begin + i] : &impl_->default_family;
                    auto& valid = batch.validation[i];
                    valid = family ? impl_->db->Family(*family, family->owner_) :
                        Status::InvalidArgument("null column family");
                    if (valid.ok()) valid = EncodeKey(family->id(), keys[begin + i], &batch.encoded[i]);
                    batch.pending[i].reset();
                    if (valid.ok()) {
                        if (for_update) impl_->for_update.insert(batch.encoded[i]);
                        if (impl_->options.serializable) impl_->reads.insert(batch.encoded[i]);
                        batch.pending[i] = impl_->writes.Find(batch.encoded[i]);
                    }
                    internal[i] = valid.ok() && !batch.pending[i] ?
                        Slice(batch.encoded[i]) : Slice(nullptr, 1);
                }
            };
            auto finish = [&](size_t begin, size_t n) {
                AXIOM_READ_STAGE_SCOPE(value_stage, ValueValidation);
                auto& batch = (begin / window) % 2 ? *next : first;
                for (size_t i = 0; i < n; ++i) {
                    auto& result = statuses[begin + i];
                    if (!batch.validation[i].ok()) result = batch.validation[i];
                    else {
                        if (batch.pending[i]) result = impl_->ReadValue(batch.encoded[i], *batch.pending[i], values + begin + i);
                        if (result.ok()) {
                            const auto* family = families ? families[begin + i] : &impl_->default_family;
                            result = impl_->db->Unwrap(family->id(), impl_->snapshot, values + begin + i);
                        }
                    }
                }
            };
            struct SourceContext { decltype(prepare)* prepare_window; decltype(finish)* finish_window; } context{&prepare, &finish};
            const Database::MultiGetSource source{&context,
                +[](void* opaque, size_t begin, size_t n, Slice* internal) {
                    (*static_cast<SourceContext*>(opaque)->prepare_window)(begin, n, internal);
                },
                +[](void* opaque, size_t begin, size_t n) {
                    (*static_cast<SourceContext*>(opaque)->finish_window)(begin, n);
                }};
            return impl_->db->engine->MultiGet(ReadOptions{impl_->snapshot}, count, values, statuses, source);
        }
        for (size_t begin = 0; begin < count;) {
            const size_t n = std::min(window, count - begin);
            std::array<std::string, window> encoded;
            std::array<Slice, window> internal;
            std::array<Status, window> validation;
            std::array<std::optional<TransactionWriteSet::Value>, window> pending{};
            for (size_t i = 0; i < n; ++i) {
                const auto* family = families ? families[begin + i] : &impl_->default_family;
                validation[i] = family ? impl_->db->Family(*family, family->owner_) :
                    Status::InvalidArgument("null column family");
                if (validation[i].ok()) validation[i] = EncodeKey(family->id(), keys[begin + i], &encoded[i]);
            }
            if (for_update && impl_->pessimistic_owner) {
                std::array<TransactionLockManager::Request, window> requests;
                size_t request_count = 0;
                for (size_t i = 0; i < n; ++i)
                    if (validation[i].ok()) requests[request_count++] = {encoded[i], {}, false};
                // The existing guard releases the family lock while waiting.
                // A persistent owner retains these exact-key locks through
                // Commit/Rollback, including keys read as absent or privately.
                DB::Impl::KeyAccessGuard guard(*impl_->db, requests.data(), request_count,
                    impl_->options.lock_timeout_ms, impl_->write_options.no_slowdown,
                    lock, impl_->pessimistic_owner);
                if (!guard.status.ok()) {
                    if (guard.status.code() == Status::Code::kAborted) impl_->Finish();
                    return fail(guard.status);
                }
                // Drop/Close can proceed while a lock waiter sleeps. Resolve
                // family validity again after reacquiring its lifetime lock.
                for (size_t i = 0; i < n; ++i) {
                    const auto* family = families ? families[begin + i] : &impl_->default_family;
                    if (validation[i].ok()) validation[i] = impl_->db->Family(*family, family->owner_);
                }
            }
            for (size_t i = 0; i < n; ++i) {
                if (validation[i].ok()) {
                    if (for_update) impl_->for_update.insert(encoded[i]);
                    if (impl_->options.serializable) impl_->reads.insert(encoded[i]);
                    pending[i] = impl_->writes.Find(encoded[i]);
                }
                // Invalid and private keys consume no device I/O. Overlay the
                // private result after the kernel has initialized its outputs.
                internal[i] = validation[i].ok() && !pending[i] ? Slice(encoded[i]) : Slice(nullptr, 1);
            }
            const auto status = impl_->db->engine->MultiGet(ReadOptions{impl_->snapshot},
                internal.data(), n, values + begin, statuses + begin);
            for (size_t i = 0; i < n; ++i) {
                auto& result = statuses[begin + i];
                if (!validation[i].ok()) result = validation[i];
                else {
                    if (pending[i]) result = impl_->ReadValue(encoded[i], *pending[i], values + begin + i);
                    if (result.ok()) {
                        const auto* family = families ? families[begin + i] : &impl_->default_family;
                        result = impl_->db->Unwrap(family->id(), impl_->snapshot, values + begin + i);
                    }
                }
            }
            if (!status.ok()) {
                for (size_t i = begin + n; i < count; ++i) { values[i].clear(); statuses[i] = status; }
                return status;
            }
            begin += n;
        }
        return Status::OK();
    } catch (const std::bad_alloc&) { return fail(Status::Busy("transaction MultiGet allocation failed")); }
    catch (const std::system_error& error) { return fail(Status::FromError(error.code())); }
}

Status Transaction::SetSavePoint() {
    std::shared_lock<FamilyMutex> lock(impl_->db->families);
    const auto status = impl_->Ready();
    if (!status.ok()) return status;
    try {
        impl_->savepoints.push_back({impl_->writes, impl_->empty_ranges.size(), impl_->untracked.size(),
                                     impl_->untracked_bytes.size()});
        return Status::OK();
    }
    catch (const std::bad_alloc&) { return Status::Busy("savepoint allocation failed"); }
}
Status Transaction::RollbackToSavePoint() {
    std::shared_lock<FamilyMutex> lock(impl_->db->families);
    const auto status = impl_->Ready();
    if (!status.ok()) return status;
    if (impl_->savepoints.empty()) return Status::NotFound("no transaction savepoint");
    impl_->writes = std::move(impl_->savepoints.back().writes);
    impl_->empty_ranges.resize(impl_->savepoints.back().empty_ranges);
    impl_->untracked.resize(impl_->savepoints.back().untracked);
    impl_->untracked_bytes.resize(impl_->savepoints.back().untracked_bytes); impl_->savepoints.pop_back();
    return Status::OK();
}
Status Transaction::Rollback() { impl_->Finish(); return Status::OK(); }

Status Transaction::RequireEmptyRange(const ColumnFamilyHandle& family, Slice lower, Slice upper) {
    return AddEmptyRange(family, lower, upper, {});
}
Status Transaction::RequireEmptyRangeUnlessPut(const ColumnFamilyHandle& family, Slice lower,
                                             Slice upper, Slice restored_key) {
    return AddEmptyRange(family, lower, upper, restored_key);
}
Status Transaction::AddEmptyRange(const ColumnFamilyHandle& family, Slice lower, Slice upper,
                                std::optional<Slice> restored_key) {
    std::shared_lock<FamilyMutex> lock(impl_->db->families);
    auto status = impl_->Ready();
    if (status.ok()) status = impl_->db->Family(family, family.owner_);
    if (!status.ok()) return status;
    if (!lower.valid() || !upper.valid() || lower.compare(upper) >= 0)
        return Status::InvalidArgument("invalid empty-range predicate");
    if (impl_->db->Ttl(family.id())) return Status::NotSupported("empty-range predicates on TTL families");
    try {
        Impl::EmptyRange range;
        status = EncodeKey(family.id(), lower, &range.first);
        if (status.ok()) status = EncodeKey(family.id(), upper, &range.end);
        if (status.ok() && restored_key) {
            range.restored_key.emplace();
            status = EncodeKey(family.id(), *restored_key, &*range.restored_key);
        }
        if (status.ok()) impl_->empty_ranges.push_back(std::move(range));
        return status;
    } catch (const std::bad_alloc&) { return Status::Busy("empty-range allocation failed"); }
}

Status Transaction::Commit() {
    std::shared_lock<FamilyMutex> lock(impl_->db->families);
    auto status = impl_->Ready();
    if (!status.ok()) return status;
    const bool mutating = impl_->writes.Size() != 0 || !impl_->untracked.empty();
    if (mutating) { status = impl_->db->Writable(); if (!status.ok()) return status; }
    try {
        std::vector<TransactionLockManager::Request> requests;
        // The key is the conflict identity. No hash collision grants ownership
        // of an unrelated key. Descriptors borrow this transaction's stable
        // private state; the manager retains only active owners' key/range locks.
        const auto& ordered = impl_->writes.Ordered();
        requests.reserve(impl_->writes.Size() + impl_->for_update.size() + impl_->tracked.size() +
                         impl_->reads.size() + impl_->empty_ranges.size() + (impl_->read_range ? 1 : 0));
        for (const auto id : ordered) requests.push_back({impl_->writes.At(id).first, {}, false});
        for (const auto& key : impl_->for_update)
            if (!impl_->writes.Contains(key)) requests.push_back({key, {}, false});
        for (const auto& [at, size] : impl_->tracked) {
            const auto key = std::string_view(impl_->tracked_bytes).substr(at, size);
            if (!impl_->writes.Contains(key)) requests.push_back({key, {}, false});
        }
        for (const auto& key : impl_->reads)
            if (!impl_->writes.Contains(key) && !impl_->for_update.count(key)) requests.push_back({key, {}, false});
        if (impl_->read_range) requests.push_back({Slice("", 0), Slice("\2", 1), true});
        for (const auto& range : impl_->empty_ranges)
            if (impl_->RangeRequired(range)) requests.push_back({range.first, range.end, true});
        DB::Impl::KeyAccessGuard guard(*impl_->db, requests.data(), requests.size(),
            impl_->options.lock_timeout_ms, impl_->write_options.no_slowdown, lock, impl_->pessimistic_owner);
        if (!guard.status.ok()) {
            if (guard.status.code() == Status::Code::kAborted) impl_->Finish();
            return guard.status;
        }
        if (mutating) { status = impl_->db->Writable(); if (!status.ok()) return status; }
        if (impl_->read_range && impl_->epoch != impl_->db->write_epoch.load(std::memory_order_acquire))
            return Status::Busy("serializable iterator observed a concurrent mutation");
        std::vector<Slice> validation_keys;
        validation_keys.reserve(requests.size() - (impl_->read_range ? 1 : 0));
        for (const auto& request : requests) if (!request.range) {
            status = impl_->CheckFamily(request.first);
            if (!status.ok()) return status;
            validation_keys.push_back(request.first);
        }
        for (const auto family : impl_->untracked_families) {
            const auto* registered = impl_->db->registry.Find(family);
            if (!registered || registered->state != ColumnFamilyRegistry::State::kLive)
                return Status::InvalidArgument("transaction refers to a dropped column family");
        }
        bool changed = false;
        status = impl_->db->engine->HasWritesSinceLocked(validation_keys.data(),
            validation_keys.size(), impl_->snapshot, &changed);
        if (!status.ok()) return status;
        if (changed) return Status::Busy("transaction key changed after its snapshot");
        for (const auto& range : impl_->empty_ranges) {
            if (!impl_->RangeRequired(range)) continue;
            status = impl_->CheckFamily(range.first); if (!status.ok()) return status;
            // Only our private tombstones may hide current committed keys.
            // No snapshot-old absence is accepted, and no full-range copy is
            // needed. The acquired range blocks mutation until publication.
            const auto first = std::lower_bound(ordered.begin(), ordered.end(), range.first,
                [&](size_t id, std::string_view key) { return impl_->writes.At(id).first < key; });
            for (auto it = first; it != ordered.end(); ++it) {
                const auto entry = impl_->writes.At(*it);
                if (entry.first >= range.end) break;
                if (!IsDeletion(entry.second.type)) return Status::Busy("required range contains a pending key");
            }
            ReadOptions read;
            read.iterate_lower_bound = range.first; read.iterate_upper_bound = range.end;
            auto iterator = impl_->db->engine->NewIterator(read); iterator->SeekToFirst();
            while (iterator->Valid()) {
                const auto pending = impl_->writes.Find(iterator->key().view());
                if (!pending || !IsDeletion(pending->type)) return Status::Busy("required range is no longer empty");
                iterator->Next();
            }
            status = iterator->status(); if (!status.ok()) return status;
        }
        WriteBatch batch;
        const uint64_t commit_time = impl_->db->compaction_filters->HasTtl() ?
            impl_->db->compaction_filters->NowMicros() : 0;
        for (const auto id : ordered) {
            const auto [key, value] = impl_->writes.At(id);
            Slice bytes(value.bytes); std::vector<uint8_t> ttl_value;
            if (!IsDeletion(value.type) && impl_->db->compaction_filters->HasTtl()) {
                uint32_t family; size_t prefix;
                status = ColumnFamilyRegistry::DecodePrefix(key, &family, &prefix);
                if (!status.ok()) return status;
                if (const uint64_t ttl = impl_->db->Ttl(family)) {
                    TtlValue decoded; status = TtlValue::Decode(bytes, &decoded);
                    if (status.ok()) status = TtlValue::Write(decoded.payload, commit_time, ttl, &ttl_value);
                    if (!status.ok()) return status;
                    bytes = {ttl_value.data(), ttl_value.size()};
                }
            }
            status = IsDeletion(value.type) ? batch.Delete(key) : value.type == RecordType::kMerge ?
                batch.Merge(key, bytes) : batch.Put(key, bytes);
            if (!status.ok()) return status;
        }
        for (const auto& write : impl_->untracked) {
            const std::string_view bytes(impl_->untracked_bytes);
            status = batch.Put(bytes.substr(write.key, write.key_size),
                               bytes.substr(write.key + write.key_size, write.value_size));
            if (!status.ok()) return status;
        }
        if (impl_->db->transaction_validation_test_hook) impl_->db->transaction_validation_test_hook();
        if (mutating) { status = impl_->db->Writable(); if (!status.ok()) return status; }
        uint64_t durable_mark = 0;
        status = impl_->db->engine->WriteKeyOwned(impl_->write_options, batch, &durable_mark);
        if (batch.Count() != 0) guard.Published(status);
        if (status.ok()) {
            impl_->Finish();
            guard.Release();
            // Dependent transactions enqueue after these visible writes. Their
            // prefix barrier includes this commit even if this caller is slow
            // to resume. No key, snapshot or publication owner spans the wait.
            lock.unlock();
            if (impl_->write_options.sync) status = impl_->db->engine->WaitForWal(durable_mark);
        }
        return status;
    } catch (const std::bad_alloc&) { return Status::Busy("transaction commit allocation failed"); }
    catch (const std::system_error& error) { return Status::FromError(error.code()); }
}

namespace {
class TransactionIterator final : public Iterator {
public:
    TransactionIterator(std::shared_ptr<const void> owner, std::unique_ptr<Iterator> base,
                        IteratorWrites writes, const ReadOptions& options)
        : owner_(std::move(owner)), base_(std::move(base)), writes_(std::move(writes)),
          prefix_mode_(options.prefix_same_as_start) {
        if (options.iterate_lower_bound) lower_ = options.iterate_lower_bound->ToString();
        if (options.iterate_upper_bound) upper_ = options.iterate_upper_bound->ToString();
    }
    void Seek(Slice target) override { SeekKey(target, false); }
    void SeekForPrev(Slice target) override { SeekKey(target, true); }
    void SeekToFirst() override { prefix_.reset(); Position(std::nullopt, false); }
    void SeekToLast() override { prefix_.reset(); Position(std::nullopt, true); }
    void Next() override { Step(false); }
    void Prev() override { Step(true); }
    bool Valid() const override { return source_ != 0 && status().ok(); }
    Slice key() const override { return !Valid() ? Slice{} : source_ == 1 ? base_->key() : Slice(at_->first); }
    Slice value() const override { return !Valid() ? Slice{} : source_ == 1 ? base_->value() : Slice(at_->second.bytes); }
    Status status() const override { return error_.ok() ? base_->status() : error_; }
private:
    bool PrefixMatches(Slice key) const {
        return !prefix_ || (key.size() >= prefix_->size() &&
            std::memcmp(key.data(), prefix_->data(), prefix_->size()) == 0);
    }
    void MovePending() {
        if (!pending_) return;
        if (reverse_) {
            if (at_ == writes_.begin()) pending_ = false;
            else --at_;
        } else pending_ = ++at_ != writes_.end();
    }
    void MoveBase() { if (reverse_) base_->Prev(); else base_->Next(); }
    void Select() {
        source_ = 0; equal_ = false;
        while (error_.ok() && base_->status().ok()) {
            while (pending_ && ((lower_ && at_->first < *lower_) ||
                   (upper_ && at_->first >= *upper_) || !PrefixMatches(at_->first))) MovePending();
            const bool disk = base_->Valid() && PrefixMatches(base_->key());
            if (!disk && !pending_) return;
            const int cmp = disk && pending_ ? base_->key().compare(at_->first) : 0;
            if (disk && (!pending_ || (reverse_ ? cmp > 0 : cmp < 0))) { source_ = 1; return; }
            equal_ = disk && cmp == 0;
            if (!IsDeletion(at_->second.type)) { source_ = 2; return; }
            if (equal_) MoveBase();
            MovePending(); equal_ = false;
        }
    }
    void Position(std::optional<Slice> target, bool reverse) {
        error_ = {}; reverse_ = reverse; source_ = 0;
        if (target) {
            if (reverse) base_->SeekForPrev(*target); else base_->Seek(*target);
            if (reverse) {
                at_ = writes_.upper_bound(target->ToString());
                pending_ = at_ != writes_.begin();
                if (pending_) --at_;
            } else { at_ = writes_.lower_bound(target->ToString()); pending_ = at_ != writes_.end(); }
        } else if (reverse) {
            base_->SeekToLast(); at_ = writes_.end(); pending_ = !writes_.empty();
            if (pending_) --at_;
        } else { base_->SeekToFirst(); at_ = writes_.begin(); pending_ = at_ != writes_.end(); }
        Select();
    }
    void SeekKey(Slice target, bool reverse) {
        if (!target.valid()) { source_ = 0; error_ = Status::InvalidArgument("invalid transaction iterator key"); return; }
        if (prefix_mode_) prefix_ = target.ToString();
        Position(target, reverse);
    }
    void Step(bool reverse) {
        if (!Valid()) return;
        if (reverse_ != reverse) {
            const auto current = key().ToString();
            Position(Slice(current), reverse);
            if (!Valid()) return;
        }
        if (source_ == 1 || equal_) MoveBase();
        if (source_ == 2) MovePending();
        Select();
    }
    std::shared_ptr<const void> owner_; // Outlives the native iterator.
    std::unique_ptr<Iterator> base_;
    IteratorWrites writes_;
    IteratorWrites::const_iterator at_;
    std::optional<std::string> lower_, upper_, prefix_;
    bool prefix_mode_, reverse_ = false, pending_ = false, equal_ = false;
    int source_ = 0;
    Status error_;
};
}

std::unique_ptr<Iterator> Transaction::NewIterator(const ReadOptions& options) {
    return NewIterator(options, impl_->default_family);
}
std::unique_ptr<Iterator> Transaction::NewIterator(const ReadOptions& options, const ColumnFamilyHandle& family) {
    const auto failed = [](Status error) { return std::make_unique<FamilyIterator>(nullptr, std::string{}, std::move(error)); };
    std::shared_lock<FamilyMutex> lock(impl_->db->families);
    auto status = impl_->Ready();
    if (status.ok()) status = impl_->db->Family(family, family.owner_);
    if (options.snapshot) status = Status::InvalidArgument("transaction iterators use the transaction snapshot");
    auto prefix = ColumnFamilyRegistry::Prefix(family.id());
    std::string lower = prefix, upper = ColumnFamilyRegistry::Limit(family.id());
    if (status.ok() && options.iterate_lower_bound) status = EncodeKey(family.id(), *options.iterate_lower_bound, &lower);
    if (status.ok() && options.iterate_upper_bound) status = EncodeKey(family.id(), *options.iterate_upper_bound, &upper);
    if (!status.ok()) return failed(status);
    try {
        ReadOptions read{impl_->snapshot};
        read.iterate_lower_bound = lower; read.iterate_upper_bound = upper;
        IteratorWrites pending;
        const auto& ordered = impl_->writes.Ordered();
        const auto first = std::lower_bound(ordered.begin(), ordered.end(), lower,
            [&](size_t id, std::string_view key) { return impl_->writes.At(id).first < key; });
        for (auto it = first; it != ordered.end(); ++it) {
            const auto view = impl_->writes.At(*it);
            if (view.first >= upper) break;
            PendingWrite entry{view.second.type, std::string(view.second.bytes)};
            if (entry.type == RecordType::kMerge) {
                std::vector<uint8_t> value;
                status = impl_->ReadValue(view.first, view.second, &value);
                if (!status.ok()) return failed(status);
                entry.type = RecordType::kPut; entry.bytes.assign(value.begin(), value.end());
            }
            if (!IsDeletion(entry.type) && impl_->db->Ttl(family.id())) {
                Slice payload;
                status = TtlValue::Visible(entry.bytes, impl_->snapshot.read_time_micros(), &payload);
                if (!status.ok()) return failed(status);
                entry.bytes = payload.ToString();
            }
            pending.emplace(std::string(view.first.substr(prefix.size())), std::move(entry));
        }
        auto base = std::make_unique<FamilyIterator>(impl_->db->engine->NewIterator(read), prefix,
            Status{}, impl_->db->Ttl(family.id()) != 0, impl_->snapshot.read_time_micros());
        auto result = std::make_unique<TransactionIterator>(impl_->db, std::move(base), std::move(pending), options);
        if (impl_->options.serializable) impl_->read_range = true;
        return result;
    } catch (const std::bad_alloc&) { return failed(Status::Busy("transaction iterator allocation failed")); }
    catch (const std::system_error& error) { return failed(Status::FromError(error.code())); }
}
} // namespace axiom
