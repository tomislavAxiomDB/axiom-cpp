#pragma once

#include "axiom/slice.h"
#include "axiom/status.h"
#include "axiom/column_family.h"
#include <cstdint>
#include <vector>

namespace axiom {

// An owned, ordered write program. Constructing or decoding a batch has no
// database side effects. Database::Write supplies its atomic publication.
class WriteBatch {
public:
    enum class Type : uint8_t { kPut = 1, kDelete = 2, kDeleteRange = 3, kMerge = 4 };
    class Handler {
    public:
        virtual ~Handler() = default;
        virtual Status Record(Type type, uint32_t column_family,
                              Slice key, Slice value_or_end) = 0;
    };

    WriteBatch();
    WriteBatch(const WriteBatch&) = default;
    WriteBatch& operator=(const WriteBatch&) = default;
    WriteBatch(WriteBatch&& other);
    WriteBatch& operator=(WriteBatch&& other);
    Status Put(Slice key, Slice value, uint32_t column_family = 0);
    Status Delete(Slice key, uint32_t column_family = 0);
    Status DeleteRange(Slice begin, Slice end, uint32_t column_family = 0);
    Status Merge(Slice key, Slice operand, uint32_t column_family = 0);
    Status Put(const ColumnFamilyHandle& family, Slice key, Slice value);
    Status Delete(const ColumnFamilyHandle& family, Slice key);
    Status DeleteRange(const ColumnFamilyHandle& family, Slice begin, Slice end);
    Status Merge(const ColumnFamilyHandle& family, Slice key, Slice operand);
    void Clear();
    uint32_t Count() const { return count_; }
    size_t ByteSize() const { return bytes_.size(); }
    Slice Data() const { return {bytes_.data(), bytes_.size()}; }
    Status Iterate(Handler& handler) const;
    // Invalid encodings leave this batch unchanged. All bytes, including the
    // declared count and range bounds, are validated before it becomes usable.
    Status SetContents(Slice encoded);

private:
    friend class DB;
    Status Append(Type type, const ColumnFamilyHandle& family, Slice key, Slice value);
    Status Append(Type type, uint32_t column_family, Slice key, Slice value);
    static Status Decode(Slice bytes, Handler* handler, uint32_t* count);
    std::vector<uint8_t> bytes_;
    uint32_t count_ = 0;
    std::weak_ptr<const void> owner_;
    bool owner_bound_ = false;
};

}  // namespace axiom
