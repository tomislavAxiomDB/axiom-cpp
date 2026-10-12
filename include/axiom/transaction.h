#pragma once

#include "axiom/column_family.h"
#include "axiom/iterator.h"
#include "axiom/options.h"
#include <memory>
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
    // As GetForUpdate, each valid key (including absence) is tracked for
    // commit validation. Pessimistic transactions retain the acquired locks.
    Status MultiGetForUpdate(const Slice* keys, size_t count,
                             std::vector<uint8_t>* values, Status* statuses);
    Status MultiGetForUpdate(const ColumnFamilyHandle* const* families,
                             const Slice* keys, size_t count,
                             std::vector<uint8_t>* values, Status* statuses);
    std::unique_ptr<Iterator> NewIterator(const ReadOptions& options = {});
    std::unique_ptr<Iterator> NewIterator(const ReadOptions& options, const ColumnFamilyHandle& family);
    Status SetSavePoint();
    Status RollbackToSavePoint();
    Status Rollback();
    Status Commit();
private:
    friend class DB;
    struct Impl;
    explicit Transaction(std::unique_ptr<Impl> implementation);
    Status Read(const ColumnFamilyHandle& family, Slice key, std::vector<uint8_t>* value, bool for_update);
    Status ReadMany(const ColumnFamilyHandle* const* families, const Slice* keys, size_t count,
                    std::vector<uint8_t>* values, Status* statuses, bool for_update);
    enum class WriteKind { kPut, kDelete, kMerge };
    Status Buffer(const ColumnFamilyHandle& family, Slice key, Slice value, WriteKind kind);
    std::unique_ptr<Impl> impl_;
};
} // namespace axiom
