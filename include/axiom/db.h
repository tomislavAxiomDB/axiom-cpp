#pragma once

#include "axiom/column_family.h"
#include "axiom/iterator.h"
#include "axiom/options.h"
#include "axiom/write_batch.h"
#include <memory>
#include <vector>

namespace axiom {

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
    Status Delete(const WriteOptions& options, Slice key);
    Status Delete(const WriteOptions& options, const ColumnFamilyHandle& family, Slice key);
    Status DeleteRange(const WriteOptions& options, Slice begin, Slice end);
    Status DeleteRange(const WriteOptions& options, const ColumnFamilyHandle& family, Slice begin, Slice end);
    Status Write(const WriteOptions& options, const WriteBatch& batch);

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
    Status Close();
    bool GetIntProperty(Slice name, uint64_t* value) const;

private:
    struct Impl;
    explicit DB(std::unique_ptr<Impl> implementation);
    std::unique_ptr<ColumnFamilyHandle> MakeHandle(uint32_t id, const std::string& name) const;
    std::unique_ptr<Impl> impl_;
    ColumnFamilyHandle default_;
};
} // namespace axiom
