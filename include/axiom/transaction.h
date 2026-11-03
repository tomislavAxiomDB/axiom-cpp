#pragma once

#include "axiom/column_family.h"
#include "axiom/iterator.h"
#include "axiom/options.h"
#include <memory>
#include <optional>
#include <vector>

namespace axiom {
class DB;

struct TransactionOptions {
    enum class Mode { kOptimistic, kPessimistic };
    Mode mode = Mode::kOptimistic;
    int64_t lock_timeout_ms = 1000;
    // Validate point reads as well as writes. Iterator predicates currently
    // use a conservative DB mutation epoch, including unrelated writes.
    bool serializable = false;
};

// One caller owns a transaction. Private writes are invisible until Commit.
// Iterators capture the private writes present when they are created.
class Transaction {
public:
    ~Transaction();
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    Status Put(Slice key, Slice value);
    Status Put(const ColumnFamilyHandle& family, Slice key, Slice value);
    // Strict snapshot insertion, including private writes. An existing live
    // key returns InvalidArgument. Successful inserts retain ordinary Put's
    // commit conflict validation; no separate read dependency is needed.
    Status Insert(Slice key, Slice value);
    Status Insert(const ColumnFamilyHandle& family, Slice key, Slice value);
    Status Merge(Slice key, Slice operand);
    Status Merge(const ColumnFamilyHandle& family, Slice key, Slice operand);
    Status Delete(Slice key);
    Status Delete(const ColumnFamilyHandle& family, Slice key);
    Status Get(Slice key, std::vector<uint8_t>* value);
    Status Get(const ColumnFamilyHandle& family, Slice key, std::vector<uint8_t>* value);
    // Independent reads share this transaction's fixed snapshot and private
    // writes. The returned Status describes setup; statuses contains each key's
    // result. Serializable reads retain ordinary Get's conflict tracking.
    Status MultiGet(const Slice* keys, size_t count, std::vector<uint8_t>* values, Status* statuses);
    Status MultiGet(const ColumnFamilyHandle* const* families, const Slice* keys, size_t count,
                    std::vector<uint8_t>* values, Status* statuses);
    Status GetForUpdate(Slice key, std::vector<uint8_t>* value);
    Status GetForUpdate(const ColumnFamilyHandle& family, Slice key, std::vector<uint8_t>* value);
    // Register the same dependency/ownership as GetForUpdate without fetching
    // a value. This does not assert existence; callers may reuse a result from
    // this transaction's snapshot and private-write view.
    Status TrackForUpdate(const ColumnFamilyHandle& family, Slice key);
    // TrackForUpdate for many keys under one family lookup. The keys are kept
    // back to back in one buffer rather than one ordered-set node each; Commit
    // locks and validates every one exactly as TrackForUpdate's.
    Status TrackForUpdate(const ColumnFamilyHandle& family, const Slice* keys, size_t count);
    // Derived writes whose conflicts this transaction already owns through
    // other tracked keys, as an index entry's source row does. Commit
    // publishes them in the same atomic batch, after the ordinary writes,
    // without locking or validating their keys. They are invisible to this
    // transaction's reads and iterators. A key written here must not repeat or
    // also be written through Put/Insert/Merge/Delete. TTL families are not
    // supported. One family lookup covers the whole call.
    Status PutUntracked(const ColumnFamilyHandle& family, const Slice* keys, const Slice* values, size_t count);
    // As GetForUpdate, each valid key (including absence) is tracked for
    // commit validation. Pessimistic transactions retain the acquired locks.
    Status MultiGetForUpdate(const Slice* keys, size_t count,
                             std::vector<uint8_t>* values, Status* statuses);
    Status MultiGetForUpdate(const ColumnFamilyHandle* const* families,
                             const Slice* keys, size_t count,
                             std::vector<uint8_t>* values, Status* statuses);
    std::unique_ptr<Iterator> NewIterator(const ReadOptions& options = {});
    std::unique_ptr<Iterator> NewIterator(const ReadOptions& options, const ColumnFamilyHandle& family);
    // Require [lower, upper) to be empty in the current committed view plus
    // this transaction's writes at Commit. Exact range ownership spans the
    // check and publication, preventing concurrent inserts (phantoms). A
    // violated predicate returns Busy. TTL families are not supported.
    Status RequireEmptyRange(const ColumnFamilyHandle& family, Slice lower, Slice upper);
    // The same predicate, waived only if the final private writes contain a
    // Put of restored_key in this family. That Put retains ordinary conflict
    // ownership/validation. Used when a relational parent is deleted and then
    // restored in the same transaction. A Delete or unresolved Merge does not
    // waive the predicate; savepoint rollback restores the applicable writes.
    Status RequireEmptyRangeUnlessPut(const ColumnFamilyHandle& family, Slice lower,
                                     Slice upper, Slice restored_key);
    Status SetSavePoint();
    Status RollbackToSavePoint();
    Status Rollback();
    Status Commit();
private:
    friend class DB;
    struct Impl;
    explicit Transaction(std::unique_ptr<Impl> implementation);
    Status Read(const ColumnFamilyHandle& family, Slice key, std::vector<uint8_t>* value, bool for_update,
                bool track_only = false);
    Status ReadMany(const ColumnFamilyHandle* const* families, const Slice* keys, size_t count,
                    std::vector<uint8_t>* values, Status* statuses, bool for_update);
    enum class WriteKind { kPut, kDelete, kMerge, kInsert };
    Status Buffer(const ColumnFamilyHandle& family, Slice key, Slice value, WriteKind kind);
    Status AddEmptyRange(const ColumnFamilyHandle& family, Slice lower, Slice upper,
                         std::optional<Slice> restored_key);
    std::unique_ptr<Impl> impl_;
};
} // namespace axiom
