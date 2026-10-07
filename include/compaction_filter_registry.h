#pragma once

#include "axiom/compaction_filter.h"
#include "column_family_registry.h"
#include "ttl_value.h"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>

namespace axiom {
class CompactionFilterRegistry {
public:
    using Requested = std::map<std::string, std::shared_ptr<const CompactionFilter>>;
    explicit CompactionFilterRegistry(Requested requested = {}, bool prefixed = true,
                                      std::shared_ptr<const Clock> clock = {})
        : requested_(std::move(requested)), prefixed_(prefixed), clock_(std::move(clock)) {}
    static Status Name(const std::shared_ptr<const CompactionFilter>& filter, std::string* name) {
        name->clear();
        if (!filter) return {};
        try {
            const char* text = filter->Name();
            if (!text) return Status::InvalidArgument("null compaction filter name");
            const size_t size = strnlen(text, 1025);
            if (size == 0 || size > 1024) return Status::InvalidArgument("invalid compaction filter name");
            name->assign(text, size); return {};
        } catch (...) { return Status::IOError("compaction filter Name threw"); }
    }
    Status Initialize(ColumnFamilyRegistry& families, bool* changed_out = nullptr) {
        bool changed = false;
        for (auto& family : families.entries) {
            if (family.state == ColumnFamilyRegistry::State::kDropped) continue;
            const auto found = requested_.find(family.name);
            const auto filter = found == requested_.end() ? nullptr : found->second;
            std::string name; const auto status = Name(filter, &name);
            if (!status.ok()) return status;
            if (!family.compaction_filter.empty() && family.compaction_filter != name)
                return Status::InvalidArgument("missing or mismatched compaction filter for family " + family.name);
            if (family.compaction_filter != name) { family.compaction_filter = name; changed = true; }
            if (filter || family.ttl_seconds) Install(family.id, filter, family.ttl_seconds);
        }
        for (const auto& [name, filter] : requested_)
            if (std::none_of(families.entries.begin(), families.entries.end(), [&](const auto& family) {
                return family.name == name && family.state != ColumnFamilyRegistry::State::kDropped;
            })) return Status::InvalidArgument("compaction filter names an unknown family: " + name);
        if (changed_out) { *changed_out |= changed; return {}; }
        return changed ? families.Persist() : Status::OK();
    }
    void Install(uint32_t family, std::shared_ptr<const CompactionFilter> filter, uint64_t ttl_seconds = 0) {
        if (ttl_seconds) {
            filter = std::make_shared<TtlCompactionFilter>(std::move(filter), clock_);
            ttl_.store(true, std::memory_order_release);
        }
        if (!filter) return;
        std::unique_lock<std::shared_mutex> lock(mutex_);
        filters_.insert_or_assign(family, std::move(filter)); any_.store(true, std::memory_order_release);
    }
    bool Any() const { return any_.load(std::memory_order_acquire); }
    bool HasTtl() const { return ttl_.load(std::memory_order_acquire); }
    uint64_t NowMicros() const { return ClockMicros(clock_); }
    std::shared_ptr<const CompactionFilter> Lookup(Slice key, Slice* user_key) const {
        uint32_t family = 0; size_t prefix = 0;
        if (prefixed_ && !ColumnFamilyRegistry::DecodePrefix(key, &family, &prefix).ok()) return {};
        *user_key = {key.data() ? key.data() + prefix : nullptr, key.size() - prefix};
        std::shared_lock<std::shared_mutex> lock(mutex_);
        const auto found = filters_.find(family); return found == filters_.end() ? nullptr : found->second;
    }
    void Refused(Status status) const {
        std::lock_guard<std::mutex> lock(error_mutex_);
        last_error_ = std::move(status); refusals_.fetch_add(1, std::memory_order_release);
    }
    uint64_t Refusals() const { return refusals_.load(std::memory_order_acquire); }
    Status LastError() const { std::lock_guard<std::mutex> lock(error_mutex_); return last_error_; }
    CompactionFilter::Decision Apply(Slice key, uint64_t sequence, bool bottommost,
                                     Slice value, std::vector<uint8_t>* replacement,
                                     size_t output_limit) const {
        using Decision = CompactionFilter::Decision;
        Slice user_key; const auto filter = Lookup(key, &user_key);
        if (!filter) return Decision::kKeep;
        replacement->clear(); Decision decision = Decision::kKeep;
        Status status;
        try { status = filter->Filter({sequence, bottommost}, user_key, value, &decision, replacement); }
        catch (...) { status = Status::IOError("compaction filter threw"); }
        if (status.ok() && decision != Decision::kKeep && decision != Decision::kRemove && decision != Decision::kChangeValue)
            status = Status::InvalidArgument("compaction filter returned an invalid decision");
        if (status.ok() && decision == Decision::kChangeValue && replacement->size() > output_limit)
            status = Status::InvalidArgument("filter value exceeds the record format limit");
        if (!status.ok()) { Refused(std::move(status)); return Decision::kKeep; }
        return decision;
    }
private:
    Requested requested_;
    bool prefixed_;
    std::shared_ptr<const Clock> clock_;
    std::atomic<bool> any_{false};
    std::atomic<bool> ttl_{false};
    mutable std::shared_mutex mutex_;
    std::map<uint32_t, std::shared_ptr<const CompactionFilter>> filters_;
    mutable std::mutex error_mutex_;
    mutable Status last_error_;
    mutable std::atomic<uint64_t> refusals_{0};
};
} // namespace axiom
