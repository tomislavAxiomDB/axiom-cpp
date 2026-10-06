#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace axiom {
class DB;

// Families share memory, routing and compaction policy. Per-family hooks are
// configured separately when merge/filter support is enabled.
struct ColumnFamilyOptions {};

class ColumnFamilyHandle {
public:
    uint32_t id() const { return id_; }
    const std::string& name() const { return name_; }
private:
    friend class DB;
    friend class WriteBatch;
    uint32_t id_ = 0;
    std::string name_;
    std::weak_ptr<const void> owner_;
};

struct ColumnFamilyDescriptor {
    uint32_t id;
    std::string name;
};
} // namespace axiom
