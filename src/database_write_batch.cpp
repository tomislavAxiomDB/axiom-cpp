#include "database.h"
#include "axiom/write_batch.h"
#include "merge_operator_registry.h"

#include <limits>

namespace axiom {
namespace {
class BatchValidation final : public WriteBatch::Handler {
public:
    explicit BatchValidation(const MergeOperatorRegistry* operators) : operators_(operators) {}
    Status Record(WriteBatch::Type type, uint32_t family,
                  Slice key, Slice value) override {
        if (family != 0)
            return Status::NotSupported("column families are not enabled");
        if (type != WriteBatch::Type::kPut && type != WriteBatch::Type::kDelete &&
            type != WriteBatch::Type::kDeleteRange && type != WriteBatch::Type::kMerge)
            return Status::NotSupported("batch operation is not enabled");
        if (type == WriteBatch::Type::kMerge && (!operators_ || !operators_->Lookup(key)))
            return Status::NotSupported("no merge operator registered for this family");
        has_merges |= type == WriteBatch::Type::kMerge;
        if (key.size() > UINT32_MAX || value.size() > UINT32_MAX ||
            key.size() > SIZE_MAX - value.size() ||
            bytes > SIZE_MAX - key.size() - value.size())
            return Status::InvalidArgument("batch byte size overflows");
        bytes += key.size() + value.size();
        if (type == WriteBatch::Type::kDeleteRange) {
            ++range_count;
            range_endpoints += key.size() + value.size();
        }
        return Status::OK();
    }
    size_t bytes = 0;
    size_t range_count = 0;
    size_t range_endpoints = 0;
    bool has_merges = false;
private:
    const MergeOperatorRegistry* operators_;
};

class BatchRangeBuilder final : public WriteBatch::Handler {
public:
    explicit BatchRangeBuilder(RangeTombstoneViews& ranges) : ranges_(ranges) {}
    Status Record(WriteBatch::Type type, uint32_t, Slice key, Slice value) override {
        if (type == WriteBatch::Type::kDeleteRange) ranges_.push_back({key, value, ordinal_});
        ++ordinal_;
        return Status::OK();
    }
private:
    RangeTombstoneViews& ranges_;
    uint64_t ordinal_ = 0;
};

class BatchBuilder final : public WriteBatch::Handler {
public:
    explicit BatchBuilder(MemtableSet& set) : set_(set) {}
    Status Record(WriteBatch::Type type, uint32_t, Slice key, Slice value) override {
        if (type == WriteBatch::Type::kDeleteRange) {
            ++ordinal_; // Coverage lives separately; preserve batch order.
            return Status::OK();
        }
        const auto* k = reinterpret_cast<const uint8_t*>(key.data());
        const auto* v = reinterpret_cast<const uint8_t*>(value.data());
        const uint64_t hash = MemtableSet::KeyShardEnabled()
            ? MemSpanHash{}({k, static_cast<uint32_t>(key.size())}) : 0;
        for (;;) {
            Memtable* table = MemtableSet::KeyShardEnabled()
                ? set_.SelectMemtableForKey(hash, 0) : set_.SelectMemtable(0);
            if (!table)
                return Status::InvalidArgument("batch exceeds one budgeted memtable set");
            const auto result = table->Put(k, key.size(), v, value.size(), ordinal_,
                type == WriteBatch::Type::kPut ? RecordType::kPut :
                type == WriteBatch::Type::kMerge ? RecordType::kMerge : RecordType::kDelete);
            if (result == Memtable::PutResult::kInserted) { ++ordinal_; return Status::OK(); }
            if (result == Memtable::PutResult::kTooLarge)
                return Status::InvalidArgument("batch record exceeds the memtable budget");
        }
    }
private:
    MemtableSet& set_;
    uint64_t ordinal_ = 0;
};

class ActiveBatchBuilder final : public WriteBatch::Handler {
public:
    ActiveBatchBuilder(MemtableSet& set, Memtable::BatchAppend& append,
                       size_t writer, bool merges, bool no_slowdown, bool single_shard = false)
        : set_(set), append_(append), writer_(writer), merges_(merges),
          no_slowdown_(no_slowdown), single_shard_(single_shard) {}
    Status Record(WriteBatch::Type type, uint32_t, Slice key, Slice value) override {
        const auto* k = reinterpret_cast<const uint8_t*>(key.data());
        const auto* v = reinterpret_cast<const uint8_t*>(value.data());
        const uint64_t hash = MemtableSet::KeyShardEnabled()
            ? MemSpanHash{}({k, static_cast<uint32_t>(key.size())}) : 0;
        for (;;) {
            auto* table = MemtableSet::KeyShardEnabled()
                ? set_.SelectMemtableForKey(hash, writer_) : set_.SelectMemtable(writer_);
            if (!table) {
                capacity_shortage = true;
                return Status::Busy("active memtable capacity cannot admit the batch");
            }
            if (single_shard_ && first_shard_ && first_shard_ != table) {
                needs_exclusive = true;
                return Status::Busy("batch spans writer shards");
            }
            first_shard_ = table;
            const auto result = append_.Prepare(*table, k, key.size(), v, value.size(), ordinal_,
                type == WriteBatch::Type::kPut ? RecordType::kPut :
                type == WriteBatch::Type::kMerge ? RecordType::kMerge : RecordType::kDelete,
                merges_, no_slowdown_);
            if (result == Memtable::PutResult::kInserted) { ++ordinal_; return Status::OK(); }
            if (result == Memtable::PutResult::kBusy) return Status::Busy("memtable writer is active");
            if (result == Memtable::PutResult::kTooLarge)
                return Status::InvalidArgument("batch record exceeds memtable limits");
            if (single_shard_) {
                capacity_shortage = true;
                return Status::Busy("batch needs additional shard capacity");
            }
        }
    }
    bool capacity_shortage = false;
    bool needs_exclusive = false;
private:
    MemtableSet& set_;
    Memtable::BatchAppend& append_;
    size_t writer_;
    bool merges_, no_slowdown_, single_shard_;
    Memtable* first_shard_ = nullptr;
    uint64_t ordinal_ = 0;
};
} // namespace

Database::BatchPreparationLock Database::LockBatchPreparation(bool no_wait, bool cancellable) {
    if (no_wait)
        return BatchPreparationLock(shutdown_io_, batch_write_mutex_, std::try_to_lock);
    struct Waiting {
        std::atomic<size_t>& count;
        std::mutex& mutex;
        std::condition_variable& changed;
        IoRetryContext& context;
        Waiting(std::atomic<size_t>& n, std::mutex& m, std::condition_variable& cv,
                IoRetryContext& ctx)
            : count(n), mutex(m), changed(cv), context(ctx) { count.fetch_add(1, std::memory_order_acq_rel); }
        ~Waiting() {
            if (count.fetch_sub(1, std::memory_order_release) == 1) {
                // Couple the notification with the predicate check/wait so a
                // last exclusive acquisition cannot strand sleeping readers.
                std::lock_guard<std::mutex> notification(mutex);
                changed.notify_all();
                context.NotifyAdmissionWaiters();
            }
        }
    } waiting(batch_exclusive_waiters_, batch_admission_mutex_, batch_admission_cv_, shutdown_io_);
    if (!cancellable) return BatchPreparationLock(shutdown_io_, batch_write_mutex_);
    BatchPreparationLock result(shutdown_io_, batch_write_mutex_, std::defer_lock);
    if (result.try_lock()) return result;
    IoRetryContext::AdmissionWait waiter(shutdown_io_);
    for (;;) {
        const auto epoch = waiter.epoch();
        ThrowIfWriteAdmissionRejected();
        if (result.try_lock()) return result;
        shutdown_io_.NotifyForTesting("background-batch-admission-wait");
        waiter.Wait(epoch);
    }
}

Database::SharedBatchPreparationLock Database::LockSharedBatchPreparation(bool no_wait) {
    SharedBatchPreparationLock admission(shutdown_io_, batch_write_mutex_, std::defer_lock);
    struct WaitingShared {
        std::atomic<size_t>* count = nullptr;
        void Enter(std::atomic<size_t>& waiters) {
            if (!count) { count = &waiters; count->fetch_add(1, std::memory_order_relaxed); }
        }
        ~WaitingShared() { if (count) count->fetch_sub(1, std::memory_order_relaxed); }
    } waiting;
    // Arm only after the healthy try-lock fast path, before checking again.
    if (batch_exclusive_waiters_.load(std::memory_order_acquire) == 0 && admission.try_lock()) {
        if (batch_exclusive_waiters_.load(std::memory_order_acquire) == 0) return admission;
        admission.unlock();
    }
    if (no_wait) return admission;
    IoRetryContext::AdmissionWait event(shutdown_io_);
    for (;;) {
        const auto epoch = event.epoch();
        ThrowIfWriteAdmissionRejected();
        if (batch_exclusive_waiters_.load(std::memory_order_acquire) == 0 && admission.try_lock()) {
            if (batch_exclusive_waiters_.load(std::memory_order_acquire) == 0) return admission;
            admission.unlock();
        }
        waiting.Enter(batch_shared_waiters_);
        shutdown_io_.NotifyForTesting("background-shared-batch-admission-wait");
        event.Wait(epoch);
    }
}

Status Database::DeleteRange(Slice begin, Slice end) {
    return DeleteRange(WriteOptions{}, begin, end);
}

Database::ActiveSetLock Database::LockActiveSetForWrite(bool no_wait) {
    ActiveSetLock lock(shutdown_io_, active_set_mutex_, std::defer_lock);
    ThrowIfWriteAdmissionRejected();
    if (lock.try_lock() || no_wait) return lock;
    IoRetryContext::AdmissionWait waiter(shutdown_io_);
    for (;;) {
        const auto epoch = waiter.epoch();
        ThrowIfWriteAdmissionRejected();
        if (lock.try_lock()) return lock;
        shutdown_io_.NotifyForTesting("background-active-admission-wait");
        waiter.Wait(epoch);
    }
}

Status Database::DeleteRange(const WriteOptions& options, Slice begin, Slice end) {
    WriteBatch batch;
    const auto status = batch.DeleteRange(begin, end);
    return status.ok() ? Write(options, batch) : status;
}

Status Database::Write(const WriteBatch& batch) {
    return Write(WriteOptions{}, batch);
}

Status Database::Write(const WriteOptions& options, const WriteBatch& batch) {
    uint64_t mark = 0;
    auto status = WriteBatchImpl(options, batch, false, &mark);
    if (status.ok() && options.sync) status = WaitForWal(mark);
    if (options.no_slowdown && status.IsBusy())
        no_slowdown_rejections_.fetch_add(1, std::memory_order_relaxed);
    return status;
}

Status Database::WriteKeyOwned(const WriteOptions& options, const WriteBatch& batch, uint64_t* durable_mark) {
    uint64_t mark = 0;
    auto status = WriteBatchImpl(options, batch, true, &mark);
    if (durable_mark) *durable_mark = mark;
    else if (status.ok() && options.sync) status = WaitForWal(mark);
    if (options.no_slowdown && status.IsBusy())
        no_slowdown_rejections_.fetch_add(1, std::memory_order_relaxed);
    return status;
}

bool Database::ReclaimRetiredBatchEmpty(bool wait) {
    if (!retired_batch_empty_pending_.load(std::memory_order_acquire)) return true;
    std::unique_lock<std::mutex> state_lock(batch_state_mutex_, std::defer_lock);
    if (wait) state_lock.lock();
    else if (!state_lock.try_lock()) return false;
    if (!retired_batch_empty_pending_.load(std::memory_order_acquire)) return true;
    if (!retired_batch_empty_) return false; // Another owner is draining outside this lock.
    if (!wait && (!reader_hazards_.TryWaitFor(retired_batch_empty_.get()) ||
                  !writer_hazards_.TryWaitFor(retired_batch_empty_.get()) ||
                  retired_batch_empty_->HasReaders())) return false;
    auto retired = std::move(retired_batch_empty_);
    // Never hold the reporting lock while waiting for readers: a memory sampler
    // can own flush_queue_mutex_, which a reader may still need to finish Scan.
    state_lock.unlock();
    if (wait) WaitForMemtableSetUsers(retired.get());
    state_lock.lock();
    batch_empty_predecessor_ = nullptr;
    retired.reset();
    retired_batch_empty_pending_.store(false, std::memory_order_release);
    return true;
}

Status Database::WriteBatchImpl(const WriteOptions& options, const WriteBatch& batch,
                                bool key_owned, uint64_t* wal_mark) {
    if (!config_.disable_wal)
        if (const int error = wal_error_.load(std::memory_order_acquire))
            return Status::FromError(std::error_code(error, std::system_category()));
    if (options.sync && config_.disable_wal)
        return Status::InvalidArgument("sync requires WAL enabled");
    if (batch.Count() == 0) {
        if (wal_mark) *wal_mark = wal_ring_enq_.position.load(std::memory_order_acquire);
        return Status::OK();
    }
    if (const auto admission = CheckWriteAdmission(); !admission.ok()) return admission;
    if (config_.record_format_version != kTypedRecordFormat)
        return Status::NotSupported("atomic batches require typed records");
    BatchValidation validation(config_.merge_operators.get());
    const Status valid = batch.Iterate(validation);
    if (!valid.ok()) return valid;
    if (validation.range_count == 0)
        return WritePointBatchImpl(options, batch, validation.bytes,
                                   validation.has_merges, key_owned, wal_mark);

    try {
        auto batch_lock = LockBatchPreparation(options.no_slowdown, true);
        if (const auto admission = CheckWriteAdmission(); !admission.ok()) return admission;
        if (options.no_slowdown) {
            if (!batch_lock.owns_lock()) return Status::Busy("another batch is being prepared");
            if (WritePressurePct() >= 100) return Status::Busy("write pressure requires waiting");
        }
        if (shutdown_flag_.load(std::memory_order_acquire))
            return Status::ShutdownInProgress("database is shutting down");
        if (!ReclaimRetiredBatchEmpty(!options.no_slowdown))
            return Status::Busy("an empty predecessor still has readers");
        const auto caller = caller_slack_.Enter();
        // One private batch owner, charged to the ordinary pipeline budget.
        // Optional flush batching must drain while this owner needs capacity;
        // otherwise it can wait for a partner whose allocation it prevents.
        struct Owners {
            Database& db;
            bool no_wait;
            std::unique_ptr<MemtableSet> prepared, empty;
            explicit Owners(Database& database, bool no_slowdown)
                : db(database), no_wait(no_slowdown) {
                db.batch_write_active_.store(true, std::memory_order_release);
                db.flush_backlog_cv_.notify_all();
            }
            ~Owners() {
                // The empty predecessor is no longer discoverable. Existing
                // short readers may still hold it; never delete their owner.
                if (empty && !no_wait) db.WaitForMemtableSetUsers(empty.get());
                {
                    std::lock_guard<std::mutex> lock(db.batch_state_mutex_);
                    db.preparing_batch_set_ = nullptr;
                    if (empty && no_wait) {
                        // Hand one already charged owner to the flush worker.
                        // A later batch must reap it or return Busy before
                        // taking another private image; ownership stays bounded.
                        db.retired_batch_empty_ = std::move(empty);
                        db.retired_batch_empty_pending_.store(true, std::memory_order_release);
                    } else {
                        db.batch_empty_predecessor_ = nullptr;
                    }
                    // Destruction returns the charged allocation. Keep the
                    // reporting lock until that owner actually disappears.
                    prepared.reset();
                    empty.reset();
                }
                db.batch_write_active_.store(false, std::memory_order_release);
                db.flush_backlog_cv_.notify_all();
            }
        } owners(*this, options.no_slowdown);

        if (!options.no_slowdown) ApplyWriteBackpressure(validation.bytes);
        {
            // The preparer has one request slot. Share its existing rotation
            // serialization, then release it while copying the private batch.
            auto lock = LockActiveSetForWrite(options.no_slowdown);
            if (!lock.owns_lock()) return Status::Busy("memtable rotation is active");
            const size_t bytes = AdaptiveSetBytes();
            if (validation.bytes > bytes)
                return Status::InvalidArgument("batch exceeds one memtable generation");
            owners.prepared.reset(TakePreparedMemtableSet(bytes,
                current_memtable_shards_.load(std::memory_order_relaxed), options.no_slowdown, true));
            if (!owners.prepared) return Status::Busy("no prepared memtable capacity is available");
            std::lock_guard<std::mutex> state_lock(batch_state_mutex_);
            preparing_batch_set_ = owners.prepared.get();
        }
        if (validation.range_count != 0) {
            Memtable* ranges = owners.prepared->GetMemtables().front();
            const auto charge = Memtable::RangePreparationBytes(
                validation.range_count, validation.range_endpoints);
            if (!charge || *charge > ranges->RangePreparationBudget())
                return Status::InvalidArgument("range batch exceeds its memtable memory budget");
            RangeTombstoneViews markers;
            markers.reserve(validation.range_count);
            BatchRangeBuilder range_builder(markers);
            auto status = batch.Iterate(range_builder);
            if (!status.ok()) return status;
            status = ranges->PrepareRangeTombstones(markers);
            if (!status.ok()) return status;
        }
        BatchBuilder builder(*owners.prepared);
        const Status built = batch.Iterate(builder);
        if (!built.ok()) return built;
        owners.prepared->Lock();
        owners.prepared->RequestImmediateFlush();
        if (batch_prepared_test_hook_) batch_prepared_test_hook_();

        auto active_lock = LockActiveSetForWrite(options.no_slowdown);
        if (!active_lock.owns_lock()) return Status::Busy("memtable rotation is active");
        struct EmptyRollback {
            MemtableSet* previous = nullptr;
            ~EmptyRollback() {
                if (previous) previous->ReopenEmptyAfterFailedPublication();
            }
        } empty_rollback;
        if (shutdown_flag_.load(std::memory_order_acquire))
            return Status::ShutdownInProgress("database is shutting down");
        const auto immutable_slot = [&] {
            if (options.no_slowdown)
                return immutable_memtable_sets_.load(std::memory_order_acquire) <
                       std::max<size_t>(1, config_.max_immutable_memtable_sets);
            WaitForImmutableMemtableSlot(true);
            return true;
        };
        if (MemtableSet* previous = active_memtable_set_.load(std::memory_order_relaxed)) {
            if (!immutable_slot()) return Status::Busy("immutable memtable capacity is full");
            previous->Lock();
            if (options.no_slowdown) {
                if (!writer_hazards_.TryWaitFor(previous)) {
                    previous->ReopenAfterFailedSeal();
                    return Status::Busy("the predecessor still has admitted writers");
                }
            } else {
                WaitForWriterSlots(previous);
            }
            if (previous->GetSequenceRange()) {
                previous->RequestImmediateFlush();
                std::lock_guard<std::mutex> queue_lock(flush_queue_mutex_);
                auto readable = PrepareReadableMemoryLocked(previous);
                flush_queue_.emplace_back(previous, std::string{});
                readable.Commit();
                AccountImmutableMemtableSet();
                flush_queue_len_.store(flush_queue_.size(), std::memory_order_relaxed);
                active_memtable_set_.store(nullptr, std::memory_order_release);
                flush_backlog_cv_.notify_all();
            } else {
                // Reuse the empty generation's ordinal at publication; a gap
                // would strand the L0 cohort waiting for a nonexistent run.
                // Keep its active ownership until the handoff succeeds, so an
                // allocation/sequence failure can reopen the same empty set.
                empty_rollback.previous = previous;
            }
        }
        if (!immutable_slot()) return Status::Busy("immutable memtable capacity is full");
        if (shutdown_flag_.load(std::memory_order_acquire))
            return Status::ShutdownInProgress("database is shutting down");

        // Finish allocation and acquire ownership locks BEFORE fencing later
        // sequence reservations. No reader can discover this deque entry yet.
        std::unique_lock<std::mutex> queue_lock(flush_queue_mutex_);
        std::unique_lock<std::mutex> state_lock(batch_state_mutex_);
        auto readable = PrepareReadableMemoryLocked(owners.prepared.get());
        flush_queue_.emplace_back(owners.prepared.get(), std::string{});
        struct QueueRollback {
            Database& db;
            bool committed = false;
            ~QueueRollback() { if (!committed) db.flush_queue_.pop_back(); }
        } rollback{*this};
        // External ingestion also publishes a range/point image. Acquire
        // this short handoff lock before fencing later sequence reservations.
        std::unique_lock<std::mutex> range_lock(range_publication_mutex_, std::defer_lock);
        if (validation.range_count) range_lock.lock();
        static thread_local WriteSequenceDomain::Lease sequence_lease;
        auto publication = write_sequences_.BeginPublication(
            next_sequence_number_, sequence_lease, batch.Count());
        if (publication.first() > kMaxRecordSequence ||
            batch.Count() - 1 > kMaxRecordSequence - publication.first())
            return Status::InvalidArgument("record sequence space exhausted");

        if (const auto admission = CheckWriteAdmission(); !admission.ok()) return admission;
        const auto logged = EnqueueWalBatch(options, batch, publication.first(), wal_mark);
        if (!logged.ok()) return logged;

        // Constant-size metadata and ownership handoff. Records are already
        // copied, ordered within each key, and immutable. Earlier point
        // reservations are not a dependency of this publication.
        auto range_publication = range_write_epoch_.Begin();
        for (Memtable* table : owners.prepared->GetMemtables())
            table->SetSequenceBaseForPublication(publication.first());
        ActivateMemtableSet(owners.prepared.get(), empty_rollback.previous);
        readable.Commit();
        AccountImmutableMemtableSet();
        flush_queue_len_.store(flush_queue_.size(), std::memory_order_relaxed);
        preparing_batch_set_ = nullptr;
        (void)owners.prepared.release();
        if (empty_rollback.previous) {
            owners.empty.reset(empty_rollback.previous);
            batch_empty_predecessor_ = empty_rollback.previous;
            empty_rollback.previous = nullptr;
            active_memtable_set_.store(nullptr, std::memory_order_release);
        }
        rollback.committed = true;
        state_lock.unlock();
        queue_lock.unlock();
        range_publication.Complete();
        publication.Publish();
        RotateWALAsync();
        active_lock.unlock();
        foreground_write_counters_[0].bytes.fetch_add(validation.bytes, std::memory_order_relaxed);
        foreground_write_counters_[0].operations.fetch_add(batch.Count(), std::memory_order_relaxed);
        flush_backlog_cv_.notify_all();
        compaction_cv_.notify_all();
        return Status::OK();
    } catch (const std::bad_alloc&) {
        return Status::Busy("batch preparation could not allocate within available memory");
    } catch (const std::system_error& error) {
        return Status::FromError(error.code());
    } catch (const std::exception& error) {
        return Status::IOError(error.what());
    }
}
Status Database::WritePointBatchImpl(const WriteOptions& options, const WriteBatch& batch,
                                    size_t bytes, bool has_merges, bool key_owned, uint64_t* wal_mark) {
    try {
        // Pacing reserves time on one common atomic clock. It needs no batch,
        // shard or publication ownership, just as for ordinary point writes.
        // Pressure must not turn every fitting batch into an exclusive preparer.
        if (options.no_slowdown) {
            if (WritePressurePct() >= 100) return Status::Busy("write pressure requires waiting");
        } else ApplyWriteBackpressure(bytes);
        static thread_local HazardSlotDomain<MemtableSet>::Lease writer_lease;
        auto& writer_slot = writer_hazards_.Acquire(writer_lease);
        const size_t writer = writer_slot.ordinal;
        std::optional<CallerSlack::Scope> caller;
        const auto publish = [&](Memtable::BatchAppend& append) -> Status {
            if (batch_prepared_test_hook_) batch_prepared_test_hook_();
            static thread_local WriteSequenceDomain::Lease sequence_lease;
            const auto expose = [&](uint64_t first) -> Status {
                if (first > kMaxRecordSequence ||
                    batch.Count() - 1 > kMaxRecordSequence - first)
                    return Status::InvalidArgument("record sequence space exhausted");
                if (point_batch_publication_test_hook_)
                    point_batch_publication_test_hook_(batch.Count());
                if (const auto admission = CheckWriteAdmission(); !admission.ok()) return admission;
                const auto logged = EnqueueWalBatch(options, batch, first, wal_mark);
                if (!logged.ok()) return logged;
                auto epoch = range_write_epoch_.Begin();
                append.Publish(first);
                return Status::OK();
            };
            if (key_owned) {
                // The facade retains every exact-key/range conflict until this
                // image and its sequence reservation are complete. Independent
                // owners may publish concurrently; snapshots still drain all
                // earlier reservations and latest reads validate the epoch.
                auto reservation = options.no_slowdown
                    ? write_sequences_.TryReservePrepared(next_sequence_number_, sequence_lease, batch.Count())
                    : write_sequences_.ReservePrepared(next_sequence_number_, sequence_lease, batch.Count());
                if (!reservation.valid())
                    return Status::Busy("record publication is active");
                const auto status = expose(reservation.first());
                if (!status.ok()) return status;
                reservation.Complete();
            } else {
                // Direct engine users have no exact-key ownership proof. Their
                // later writes must remain fenced until the complete batch is
                // exposed, including external-run publication interleavings.
                std::unique_lock<std::mutex> range_lock(range_publication_mutex_, std::defer_lock);
                if (options.no_slowdown) {
                    if (!range_lock.try_lock()) return Status::Busy("record publication is active");
                } else range_lock.lock();
                auto publication = write_sequences_.BeginPublication(
                    next_sequence_number_, sequence_lease, batch.Count());
                const auto status = expose(publication.first());
                if (!status.ok()) return status;
                publication.Publish();
            }
            foreground_write_counters_[writer % foreground_write_counters_.size()].bytes.fetch_add(bytes, std::memory_order_relaxed);
            foreground_write_counters_[writer % foreground_write_counters_.size()].operations.fetch_add(batch.Count(), std::memory_order_relaxed);
            return Status::OK();
        };
        // Most point batches stay in their writer's current shard. Independent
        // shard owners can copy concurrently; none may take a second shard lock
        // under shared admission, which rules out cross-shard lock cycles.
        // Exclusive waiters close admission before taking a snapshot fence or
        // changing capacity. Never carry a hazard into the exclusive fallback:
        // a rotating writer may own active_set_mutex_ while draining that token.
        {
            auto admission = LockSharedBatchPreparation(options.no_slowdown);
            if (const auto status = CheckWriteAdmission(); !status.ok()) return status;
            if (!admission.owns_lock()) return Status::Busy("batch admission requires waiting");
            {
                if (shutdown_flag_.load(std::memory_order_acquire))
                    return Status::ShutdownInProgress("database is shutting down");
                struct WriterPin {
                    std::atomic<MemtableSet*>& slot;
                    ~WriterPin() { slot.store(nullptr, std::memory_order_release); }
                } pin{writer_slot.value};
                auto* set = active_memtable_set_.load(std::memory_order_acquire);
                if (set) {
                    writer_slot.value.store(set, std::memory_order_release);
                    if (active_memtable_set_.load(std::memory_order_acquire) == set && !set->IsLocked()) {
                        if (bytes > AdaptiveSetBytes())
                            return Status::InvalidArgument("batch exceeds one memtable generation");
                        caller.emplace(caller_slack_.Enter());
                        Memtable::BatchAppend append;
                        ActiveBatchBuilder builder(*set, append, writer, has_merges,
                                                   options.no_slowdown, true);
                        const auto status = batch.Iterate(builder);
                        if (status.ok()) return publish(append);
                        if (!builder.capacity_shortage && !builder.needs_exclusive) return status;
                        // Roll back every private record before releasing the
                        // pin and retrying under exclusive capacity ownership.
                    }
                }
            }
        }
        auto batch_lock = LockBatchPreparation(options.no_slowdown, true);
        if (const auto status = CheckWriteAdmission(); !status.ok()) return status;
        if (options.no_slowdown) {
            if (!batch_lock.owns_lock()) return Status::Busy("another batch is being prepared");
            if (WritePressurePct() >= 100) return Status::Busy("write pressure requires waiting");
        }
        if (shutdown_flag_.load(std::memory_order_acquire))
            return Status::ShutdownInProgress("database is shutting down");
        if (!caller) caller.emplace(caller_slack_.Enter());
        struct Admission {
            Database& db;
            bool draining = false;
            explicit Admission(Database& database) : db(database) {}
            void RequireCapacity() {
                if (draining) return;
                draining = true;
                db.batch_write_active_.store(true, std::memory_order_release);
                db.flush_backlog_cv_.notify_all();
            }
            ~Admission() {
                if (!draining) return;
                db.batch_write_active_.store(false, std::memory_order_release);
                db.flush_backlog_cv_.notify_all();
            }
        } admission(*this);
        // An append into existing capacity creates no flush work. Wake the
        // pipeline only when admission actually needs it to release capacity;
        // broadcasting twice per transaction otherwise convoys readers on the
        // flush-queue mutex and lengthens this batch's publication dependency.
        // Rotation cannot retire these active shards until preparation either
        // publishes or rolls back. Ordinary point writers retain their fast
        // path and can write other shards throughout preparation.
        auto active_lock = LockActiveSetForWrite(options.no_slowdown);
        if (!active_lock.owns_lock()) return Status::Busy("memtable rotation is active");
        if (bytes > AdaptiveSetBytes()) return Status::InvalidArgument("batch exceeds one memtable generation");
        for (;;) {
            if (const auto status = CheckWriteAdmission(); !status.ok()) return status;
            if (shutdown_flag_.load(std::memory_order_acquire))
                return Status::ShutdownInProgress("database is shutting down");
            auto* set = active_memtable_set_.load(std::memory_order_relaxed);
            if (!set) {
                admission.RequireCapacity();
                set = AcquirePreparedMemtableSet(AdaptiveSetBytes(),
                    current_memtable_shards_.load(std::memory_order_relaxed), options.no_slowdown, true);
                if (!set) return Status::Busy("no prepared memtable capacity is available");
                active_memtable_set_.store(set, std::memory_order_release);
            }
            if (!set->IsLocked()) {
                Memtable::BatchAppend append;
                ActiveBatchBuilder builder(*set, append, writer, has_merges, options.no_slowdown);
                const auto status = batch.Iterate(builder);
                if (status.ok()) {
                    return publish(append);
                }
                if (!builder.capacity_shortage) return status;
                // append is destroyed before sealing: admitted point writers
                // must never drain behind shard locks held by this batch.
            }
            if (!set->GetSequenceRange())
                return Status::InvalidArgument("batch exceeds one budgeted memtable set");
            admission.RequireCapacity();
            if (options.no_slowdown) {
                if (immutable_memtable_sets_.load(std::memory_order_acquire) >=
                    std::max<size_t>(1, config_.max_immutable_memtable_sets))
                    return Status::Busy("immutable memtable capacity is full");
            } else WaitForImmutableMemtableSlot(true);
            set->Lock();
            struct SealRollback {
                MemtableSet* set;
                ~SealRollback() { if (set) set->ReopenAfterFailedSeal(); }
            } seal{set};
            if (options.no_slowdown) {
                if (!writer_hazards_.TryWaitFor(set)) return Status::Busy("memtable writers are active");
            } else WaitForWriterSlots(set);
            const size_t successor_shards = SuccessorMemtableShardCount(set);
            std::unique_lock<std::mutex> queue_lock(flush_queue_mutex_, std::defer_lock);
            if (options.no_slowdown) {
                if (!queue_lock.try_lock()) return Status::Busy("flush queue is active");
            } else queue_lock.lock();
            auto readable = PrepareReadableMemoryLocked(set);
            flush_queue_.emplace_back(set, std::string{});
            readable.Commit();
            AccountImmutableMemtableSet();
            flush_queue_len_.store(flush_queue_.size(), std::memory_order_relaxed);
            active_memtable_set_.store(nullptr, std::memory_order_release);
            seal.set = nullptr;
            queue_lock.unlock();
            RotateWALAsync();
            flush_backlog_cv_.notify_all();
            active_memtable_set_.store(AcquirePreparedMemtableSet(AdaptiveSetBytes(),
                successor_shards, options.no_slowdown, true), std::memory_order_release);
            if (options.no_slowdown && !active_memtable_set_.load(std::memory_order_relaxed))
                return Status::Busy("no prepared memtable capacity is available");
        }
    } catch (const std::bad_alloc&) {
        return Status::Busy("batch preparation could not allocate within available memory");
    } catch (const std::system_error& error) {
        return Status::FromError(error.code());
    } catch (const std::exception& error) {
        return Status::IOError(error.what());
    }
}
} // namespace axiom
