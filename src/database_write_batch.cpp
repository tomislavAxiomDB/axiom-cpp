#include "database.h"
#include "axiom/write_batch.h"

#include <limits>

namespace axiom {
namespace {
class BatchValidation final : public WriteBatch::Handler {
public:
    Status Record(WriteBatch::Type type, uint32_t family,
                  Slice key, Slice value) override {
        if (family != 0)
            return Status::NotSupported("column families are not enabled");
        if (type != WriteBatch::Type::kPut && type != WriteBatch::Type::kDelete &&
            type != WriteBatch::Type::kDeleteRange)
            return Status::NotSupported("batch operation is not enabled");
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
                type == WriteBatch::Type::kPut ? RecordType::kPut : RecordType::kDelete);
            if (result == Memtable::PutResult::kInserted) { ++ordinal_; return Status::OK(); }
            if (result == Memtable::PutResult::kTooLarge)
                return Status::InvalidArgument("batch record exceeds the memtable budget");
        }
    }
private:
    MemtableSet& set_;
    uint64_t ordinal_ = 0;
};
} // namespace

Status Database::DeleteRange(Slice begin, Slice end) {
    return DeleteRange(WriteOptions{}, begin, end);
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
    const auto status = WriteBatchImpl(options, batch);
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
                  retired_batch_empty_->HasReaders())) return false;
    auto retired = std::move(retired_batch_empty_);
    // Never hold the reporting lock while waiting for readers: a memory sampler
    // can own flush_queue_mutex_, which a reader may still need to finish Scan.
    state_lock.unlock();
    if (wait) {
        WaitForReaderSlots(retired.get());
        retired->WaitForReaders();
    }
    state_lock.lock();
    batch_empty_predecessor_ = nullptr;
    retired.reset();
    retired_batch_empty_pending_.store(false, std::memory_order_release);
    return true;
}

Status Database::WriteBatchImpl(const WriteOptions& options, const WriteBatch& batch) {
    if (options.sync)
        return Status::NotSupported("synchronous write acknowledgement is not implemented");
    if (batch.Count() == 0) return Status::OK();
    if (!config_.disable_wal)
        return Status::NotSupported("atomic batch WAL framing is not implemented");
    if (config_.record_format_version != kTypedRecordFormat)
        return Status::NotSupported("atomic batches require typed records");
    BatchValidation validation;
    const Status valid = batch.Iterate(validation);
    if (!valid.ok()) return valid;

    try {
        std::unique_lock<std::mutex> batch_lock(batch_write_mutex_, std::defer_lock);
        if (options.no_slowdown) {
            if (!batch_lock.try_lock()) return Status::Busy("another batch is being prepared");
            if (WritePressurePct() >= 100) return Status::Busy("write pressure requires waiting");
        } else {
            batch_lock.lock();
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
                if (empty && !no_wait) {
                    db.WaitForReaderSlots(empty.get());
                    empty->WaitForReaders();
                }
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
            std::unique_lock<std::shared_mutex> lock(active_set_mutex_, std::defer_lock);
            if (options.no_slowdown) {
                if (!lock.try_lock()) return Status::Busy("memtable rotation is active");
            } else {
                lock.lock();
            }
            const size_t bytes = AdaptiveSetBytes();
            if (validation.bytes > bytes)
                return Status::InvalidArgument("batch exceeds one memtable generation");
            owners.prepared.reset(TakePreparedMemtableSet(bytes,
                current_memtable_shards_.load(std::memory_order_relaxed), options.no_slowdown));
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

        std::unique_lock<std::shared_mutex> active_lock(active_set_mutex_, std::defer_lock);
        if (options.no_slowdown) {
            if (!active_lock.try_lock()) return Status::Busy("memtable rotation is active");
        } else {
            active_lock.lock();
        }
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
            WaitForImmutableMemtableSlot();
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
                flush_queue_.emplace_back(previous, std::string{});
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
        flush_queue_.emplace_back(owners.prepared.get(), std::string{});
        struct QueueRollback {
            Database& db;
            bool committed = false;
            ~QueueRollback() { if (!committed) db.flush_queue_.pop_back(); }
        } rollback{*this};
        static thread_local WriteSequenceDomain::Lease sequence_lease;
        auto publication = write_sequences_.BeginPublication(
            next_sequence_number_, sequence_lease, batch.Count());
        if (publication.first() > kMaxRecordSequence ||
            batch.Count() - 1 > kMaxRecordSequence - publication.first())
            return Status::InvalidArgument("record sequence space exhausted");

        // Constant-size metadata and ownership handoff. Records are already
        // copied, ordered within each key, and immutable. Earlier point
        // reservations are not a dependency of this publication.
        struct RangePublication {
            std::atomic<uint64_t>* epoch;
            explicit RangePublication(std::atomic<uint64_t>* e) : epoch(e) {
                if (epoch) epoch->fetch_add(1, std::memory_order_acq_rel);
            }
            void Finish() {
                if (epoch) {
                    epoch->fetch_add(1, std::memory_order_release);
                    epoch = nullptr;
                }
            }
            ~RangePublication() { Finish(); }
        } range_publication(validation.range_count ? &range_write_epoch_ : nullptr);
        for (Memtable* table : owners.prepared->GetMemtables())
            table->SetSequenceBaseForPublication(publication.first());
        ActivateMemtableSet(owners.prepared.get(), empty_rollback.previous);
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
        publication.Publish();
        range_publication.Finish();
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
} // namespace axiom
