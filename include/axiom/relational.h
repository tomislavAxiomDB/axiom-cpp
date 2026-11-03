#pragma once

#include "axiom/db.h"
#include <functional>
#include <optional>
#include <variant>

namespace axiom::relational {

enum class Type : uint8_t { kInt64, kUint64, kDouble, kBool, kText, kBytes };
using Value = std::variant<std::monostate, int64_t, uint64_t, double, bool, std::string>;
using Row = std::vector<Value>;
using TableId = uint64_t;

struct Column {
    std::string name;
    Type type = Type::kInt64;
    bool nullable = false;
};
enum class IndexState : uint8_t { kBuilding, kReady };
struct Index {
    std::string name;
    std::vector<uint32_t> columns;
    std::vector<uint32_t> include;
    bool unique = false;
    bool nulls_distinct = true;
    // Assigned by the catalog. Input definitions must leave id at zero.
    uint64_t id = 0;
    IndexState state = IndexState::kReady;
};
// Immediate MATCH SIMPLE / RESTRICT: a NULL component skips the check;
// deleting or changing a referenced key with children is rejected. References
// target a primary key or a ready unique index. The child columns must prefix
// its primary key or a ready secondary index. No implicit index is allocated.
struct ForeignKey {
    std::string name;
    std::vector<uint32_t> columns;
    TableId referenced_table = 0; // zero means this table at CreateTable
    std::vector<uint32_t> referenced_columns; // empty selects the parent's PK
};
struct Schema {
    std::string name;
    std::vector<Column> columns;
    std::vector<uint32_t> primary_key;
    std::vector<Index> indexes;
    std::vector<ForeignKey> foreign_keys;
};

// Bounds are tuples in the selected key's column order. Partial tuples select
// whole prefixes: [prefix, prefix] with inclusive upper matches that prefix.
// Empty projection means all columns; otherwise output follows projection order.
struct ScanOptions {
    std::optional<Row> lower;
    std::optional<Row> upper;
    bool lower_inclusive = true;
    bool upper_inclusive = false;
    bool reverse = false;
    std::vector<uint32_t> projection;
};

class Cursor {
public:
    ~Cursor();
    Cursor(const Cursor&) = delete;
    Cursor& operator=(const Cursor&) = delete;
    bool Valid() const;
    const Row& row() const;
    const Row& primary_key() const;
    void Next(); // advances in the requested direction
    Status status() const;
    bool index_only() const;
private:
    friend class Transaction;
    struct Impl;
    explicit Cursor(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

class Transaction {
public:
    ~Transaction();
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    Status Insert(TableId table, const Row& row);
    Status Update(TableId table, const Row& primary_key, const Row& row);
    Status Upsert(TableId table, const Row& row);
    Status Delete(TableId table, const Row& primary_key);
    Status Get(TableId table, const Row& primary_key, Row* row);
    Status GetForUpdate(TableId table, const Row& primary_key, Row* row);
    Status MultiGet(TableId table, const Row* keys, size_t count, Row* rows, Status* statuses);
    Status MultiGetForUpdate(TableId table, const Row* keys, size_t count, Row* rows, Status* statuses);
    // A heterogeneous batch still uses one native grouped read, including
    // update-read conflict tracking; it is not a loop of point I/O requests.
    Status MultiGet(const TableId* tables, const Row* keys, size_t count, Row* rows, Status* statuses);
    Status MultiGetForUpdate(const TableId* tables, const Row* keys, size_t count, Row* rows, Status* statuses);
    Status Scan(TableId table, const ScanOptions& options, std::unique_ptr<Cursor>* cursor);
    Status ScanIndex(TableId table, const std::string& index, const ScanOptions& options,
                     std::unique_ptr<Cursor>* cursor);
    Status SetSavePoint();
    Status RollbackToSavePoint();
    Status Commit();
    Status Rollback();
private:
    friend class Database;
    struct Impl;
    explicit Transaction(std::unique_ptr<Impl> impl);
    Status Read(TableId table, const Row& key, Row* row, bool for_update);
    Status ReadMany(const TableId* tables, bool same_table, const Row* keys,
                    size_t count, Row* rows, Status* statuses, bool for_update);
    Status Write(TableId table, const Row* key, const Row* row, unsigned mode);
    Status MakeCursor(TableId table, const std::string* index, const ScanOptions& options,
                      std::unique_ptr<Cursor>* cursor);
    std::unique_ptr<Impl> impl_;
};

class Database {
public:
    static Status Open(const Options& options, const std::string& directory,
                       std::unique_ptr<Database>* result);
    ~Database();
    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;
    Status CreateTable(const Schema& definition, TableId* table);
    Status FindTable(const std::string& name, TableId* table) const;
    Status DescribeTable(TableId table, Schema* definition) const;
    Status ListTables(std::vector<std::pair<TableId, Schema>>* tables) const;
    Status DropTable(TableId table);
    // BeginIndex durably registers BUILDING. Writes maintain it immediately;
    // queries refuse it until ResumeIndex has completed its backfill.
    // ResumeIndex backfills disjoint key ranges on `builders` threads (0: one per
    // hardware thread); progress reports the rows copied so far, serialized.
    Status BeginIndex(TableId table, const Index& definition);
    // stats, if given, receives this call's committed batches, the batches
    // redone after a commit conflict, and READY publication's time waiting for
    // other schema changes and committing the catalog.
    struct IndexBuildStats { uint64_t batches = 0, retries = 0; double ready_lock_seconds = 0, ready_commit_seconds = 0; };
    Status ResumeIndex(TableId table, const std::string& index,
                       const std::function<void(uint64_t)>& progress = {}, size_t builders = 0,
                       IndexBuildStats* stats = nullptr);
    Status CreateIndex(TableId table, const Index& definition);
    Status DropIndex(TableId table, const std::string& index);
    Status BeginTransaction(const WriteOptions& writes, const TransactionOptions& options,
                            std::unique_ptr<Transaction>* transaction);
    Status Flush();
    Status Close();
    bool GetIntProperty(Slice name, uint64_t* value) const;
    bool GetProperty(Slice name, std::string* value) const;
    // Tests install this before starting transactions. Commit calls it after
    // validating against the published schema, before publishing its writes.
    void SetCommitTestHook(std::function<void()> hook);
private:
    struct Impl;
    explicit Database(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> impl_;
    friend class Transaction;
    friend class Cursor;
};

} // namespace axiom::relational
