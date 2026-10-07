#pragma once

#include "axiom/status.h"
#include "axiom/slice.h"
#include <cstdint>
#include <string>
#include <vector>

namespace axiom {

class ColumnFamilyRegistry {
public:
    enum class State : uint8_t { kLive = 0, kDropPending = 1, kDropped = 2 };
    struct Entry {
        uint32_t id; State state; std::string name;
        std::string merge_operator, compaction_filter;
        uint64_t ttl_seconds = 0;
    };
    explicit ColumnFamilyRegistry(std::string directory) : directory_(std::move(directory)) {}
    Status Open(bool create_if_missing, bool error_if_exists, uint64_t default_ttl_seconds = 0);
    Status Persist();
    const Entry* Find(uint32_t id) const;
    Entry* Find(uint32_t id);
    std::vector<Entry> entries;
    uint64_t next_id = 1;
    static std::string Prefix(uint32_t id);
    static std::string Limit(uint32_t id);
    static Status DecodePrefix(Slice key, uint32_t* id, size_t* length);
private:
    std::string directory_;
};
} // namespace axiom
