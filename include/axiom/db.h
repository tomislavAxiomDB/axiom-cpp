#pragma once

#include "axiom/column_family.h"
#include "axiom/iterator.h"
#include "axiom/options.h"
#include "axiom/write_batch.h"
#include "axiom/transaction.h"
#include "axiom/checkpoint.h"
#include <memory>
#include <functional>
#include <vector>

namespace axiom {
struct CheckpointImage;
struct ExternalFileInfo;

// Public ownership boundary. No engine headers are needed by callers.
class DB {
public:
    static Status Open(const Options& options, const std::string& directory,
                       std::unique_ptr<DB>* result);
    ~DB();
    DB(const DB&) = delete;
    DB& operator=(const DB&) = delete;

    const ColumnFamilyHandle& DefaultColumnFamily() const;
    Status CreateColumnFamily(Slice name, const ColumnFamilyOptions& options,
                              std::unique_ptr<ColumnFamilyHandle>* handle);
    Status GetColumnFamily(Slice name, std::unique_ptr<ColumnFamilyHandle>* handle) const;
    Status DropColumnFamily(const ColumnFamilyHandle& family);
    Status ListColumnFamilies(std::vector<ColumnFamilyDescriptor>* families) const;

    Status Put(const WriteOptions& options, Slice key, Slice value);
    Status Put(const WriteOptions& options, const ColumnFamilyHandle& family, Slice key, Slice value);
    Status Merge(const WriteOptions& options, Slice key, Slice operand);
    Status Merge(const WriteOptions& options, const ColumnFamilyHandle& family, Slice key, Slice operand);
    Status Delete(const WriteOptions& options, Slice key);
    Status Delete(const WriteOptions& options, const ColumnFamilyHandle& family, Slice key);
    Status DeleteRange(const WriteOptions& options, Slice begin, Slice end);
    Status DeleteRange(const WriteOptions& options, const ColumnFamilyHandle& family, Slice begin, Slice end);
    Status Write(const WriteOptions& options, const WriteBatch& batch);
    Status BeginTransaction(const WriteOptions& writes, const TransactionOptions& options,
                            std::unique_ptr<Transaction>* transaction);

    Snapshot GetSnapshot();
    void ReleaseSnapshot(Snapshot& snapshot) const { snapshot = {}; }
    Status Get(const ReadOptions& options, Slice key, std::vector<uint8_t>* value);
    Status Get(const ReadOptions& options, const ColumnFamilyHandle& family,
               Slice key, std::vector<uint8_t>* value);
    Status GetWithSeq(const ReadOptions& options, const ColumnFamilyHandle& family,
                      Slice key, std::vector<uint8_t>* value, uint64_t* sequence);
    Status GetWithSeq(const ReadOptions& options, Slice key,
                      std::vector<uint8_t>* value, uint64_t* sequence);
    Status MultiGet(const ReadOptions& options, const Slice* keys, size_t count,
                    std::vector<uint8_t>* values, Status* statuses);
    Status MultiGet(const ReadOptions& options, const ColumnFamilyHandle* const* families,
                    const Slice* keys, size_t count, std::vector<uint8_t>* values, Status* statuses);
    std::unique_ptr<Iterator> NewIterator(const ReadOptions& options = {});
    std::unique_ptr<Iterator> NewIterator(const ReadOptions& options, const ColumnFamilyHandle& family);
    Status Flush();
    // A consistent Directory copy. Writes/compaction resume after capture,
    // before immutable files are linked/copied. Destination must not exist.
    Status CreateCheckpoint(const std::string& directory, CheckpointInfo* info = nullptr);
    // Import one completed SstFileWriter directory at one sequence. Source
    // files remain owned by the caller; TTL timestamps are preserved.
    Status IngestExternalFile(const std::string& directory, const IngestOptions& options = {});
    Status IngestExternalFile(const ColumnFamilyHandle& family, const std::string& directory,
                              const IngestOptions& options = {});
    // Write the visible keys of [begin, end) in `family`, as of one snapshot,
    // into a new SstFileWriter bundle at `directory` (which must not exist),
    // for IngestExternalFile on another database: moving a key range as files.
    // Only live values are written, never tombstones, so the destination
    // range must be empty or deleted first; the source keeps its keys until
    // the caller deletes them. Reads only: writers and compaction continue.
    // TTL families are not supported yet.
    // Approximate on-disk bytes of [begin, end) in `family`, for deciding
    // when to split or move a range: the record pages between begin and end
    // in every run, including older versions not yet merged away. Page
    // granular: a range inside one 4 KiB page reports 0. Writes still in
    // memtables are not counted (Flush first to include them). Uses the
    // runs' in-memory page indexes; no I/O.
    Status GetApproximateSize(const ColumnFamilyHandle& family, Slice begin, Slice end,
                              uint64_t* bytes);
    Status ExportRange(const ColumnFamilyHandle& family, Slice begin, Slice end,
                       const std::string& directory, const ExportRangeOptions& options = {},
                       ExternalFileInfo* info = nullptr);
    // Compact cohorts overlapping [begin, end) through the existing bottom.
    // Missing bounds cover the entire family. File/cohort boundaries can
    // expand physical work beyond the requested keys.
    Status CompactRange(std::optional<Slice> begin = {}, std::optional<Slice> end = {});
    Status CompactRange(const ColumnFamilyHandle& family, std::optional<Slice> begin = {},
                        std::optional<Slice> end = {});
    Status Close();
    bool GetIntProperty(Slice name, uint64_t* value) const;
    // Cold diagnostic snapshots. axiom.stats returns a JSON object;
    // axiom.runs-per-tier returns a JSON array in tier order.
    bool GetProperty(Slice name, std::string* value) const;

private:
    friend class Transaction;
    friend struct TransactionTestPeer;
    friend struct IngestTestPeer;
    friend struct CheckpointTestPeer;
    friend struct ShutdownTestPeer;
    friend struct WalDurabilityTestPeer;
    friend class BackupEngine;
    struct Impl;
    explicit DB(std::shared_ptr<Impl> implementation);
    std::unique_ptr<ColumnFamilyHandle> MakeHandle(uint32_t id, const std::string& name) const;
    void SetTransactionValidationTestHook(std::function<void()> hook);
    void SetWalDurabilityTestHooks(std::function<void()> before_sync,
                                  std::function<void()> before_coverage);
    void SetTransactionActivationTestHook(std::function<void(bool)> hook);
    void SetPointBatchPublicationTestHook(std::function<void(uint64_t)> hook);
    void SetIngestTestHook(std::function<void(const char*)> hook);
    void SetCheckpointTestHook(std::function<void(const char*)> hook);
    void SetShutdownIoTestHook(int (*hook)(void*, const char*), void* argument);
    Status CaptureCheckpointImage(CheckpointImage* image, std::function<void(const char*)>* hook);
    std::shared_ptr<Impl> impl_;
    ColumnFamilyHandle default_;
};
} // namespace axiom
