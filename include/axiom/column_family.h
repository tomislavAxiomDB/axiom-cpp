#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace axiom {
class DB;
class MergeOperator;
class CompactionFilter;

// Families share memory, routing and compaction policy. Per-family hooks are
// configured separately when merge/filter support is enabled.
struct ColumnFamilyOptions {
    std::shared_ptr<const MergeOperator> merge_operator;
    std::shared_ptr<const CompactionFilter> compaction_filter;
    uint64_t ttl_seconds = 0; // zero disables TTL; persisted at creation
};

class ColumnFamilyHandle {
public:
    uint32_t id() const { return id_; }
    const std::string& name() const { return name_; }
private:
    friend class DB;
    friend class WriteBatch;
    friend class Transaction;
    uint32_t id_ = 0;
    std::string name_;
    std::weak_ptr<const void> owner_;
};

struct ColumnFamilyDescriptor {
    uint32_t id;
    std::string name;
};
} // namespace axiom
