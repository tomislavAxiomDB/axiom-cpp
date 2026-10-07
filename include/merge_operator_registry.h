#pragma once

#include "axiom/merge_operator.h"
#include "column_family_registry.h"
#include "ttl_value.h"
#include <atomic>
#include <algorithm>
#include <cstring>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>

namespace axiom {
// Per-family state only. Retain dropped-family bindings until DB destruction:
// existing snapshots/iterators may still own their old operand records.
class MergeOperatorRegistry {
public:
    using Requested = std::map<std::string, std::shared_ptr<const MergeOperator>>;
    explicit MergeOperatorRegistry(Requested requested = {}, bool prefixed = true)
        : requested_(std::move(requested)), prefixed_(prefixed) {}
    static Status Name(const std::shared_ptr<const MergeOperator>& operation, std::string* name) {
        name->clear();
        if (!operation) return {};
        try {
            const char* identity = operation->Name();
            if (!identity) return Status::InvalidArgument("null merge operator name");
            const size_t length = strnlen(identity, 1025);
            if (length == 0 || length > 1024) return Status::InvalidArgument("invalid merge operator name");
            name->assign(identity, length);
            return {};
        } catch (const std::exception& error) { return Status::IOError(error.what()); }
        catch (...) { return Status::IOError("merge operator Name threw"); }
    }
    Status Initialize(ColumnFamilyRegistry& families, bool* changed_out = nullptr) {
        bool changed = false;
        for (auto& family : families.entries) {
            if (family.state == ColumnFamilyRegistry::State::kDropped) continue;
            const auto requested = requested_.find(family.name);
            const auto operation = requested == requested_.end() ? nullptr : requested->second;
            std::string name;
            auto status = Name(operation, &name);
            if (!status.ok()) return status;
            if (!family.merge_operator.empty() && family.merge_operator != name)
                return Status::InvalidArgument("missing or mismatched merge operator for family " + family.name);
            if (family.merge_operator != name) { family.merge_operator = name; changed = true; }
            if (operation) Install(family.id, operation, family.ttl_seconds);
        }
        for (const auto& [name, operation] : requested_) {
            if (std::none_of(families.entries.begin(), families.entries.end(), [&](const auto& family) {
                return family.name == name && family.state != ColumnFamilyRegistry::State::kDropped;
            })) return Status::InvalidArgument("merge operator names an unknown family: " + name);
        }
        if (changed_out) { *changed_out |= changed; return {}; }
        return changed ? families.Persist() : Status::OK();
    }
    void Install(uint32_t family, std::shared_ptr<const MergeOperator> operation, uint64_t ttl_seconds = 0) {
        if (!operation) return;
        if (ttl_seconds) operation = std::make_shared<TtlMergeOperator>(std::move(operation));
        std::unique_lock<std::shared_mutex> lock(mutex_);
        operators_.insert_or_assign(family, std::move(operation));
        any_.store(true, std::memory_order_release);
    }
    bool Any() const { return any_.load(std::memory_order_acquire); }
    std::shared_ptr<const MergeOperator> Lookup(Slice key, Slice* user_key = nullptr) const {
        if (!Any()) return {};
        uint32_t family = 0; size_t prefix = 0;
        if (prefixed_ && !ColumnFamilyRegistry::DecodePrefix(key, &family, &prefix).ok()) return {};
        if (user_key) *user_key = {key.data() ? key.data() + prefix : nullptr, key.size() - prefix};
        std::shared_lock<std::shared_mutex> lock(mutex_);
        const auto found = operators_.find(family);
        return found == operators_.end() ? nullptr : found->second;
    }
private:
    Requested requested_;
    bool prefixed_;
    std::atomic<bool> any_{false};
    mutable std::shared_mutex mutex_;
    std::map<uint32_t, std::shared_ptr<const MergeOperator>> operators_;
};
} // namespace axiom
