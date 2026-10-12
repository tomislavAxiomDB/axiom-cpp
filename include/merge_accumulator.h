#pragma once

#include "axiom/merge_operator.h"
#include <algorithm>
#include <exception>
#include <limits>

namespace axiom {

// Consume operands newest to oldest without a vector per historical version.
// Two value-sized buffers are reused; residency depends on the composed value,
// not the number of versions. The key is borrowed from the caller's read lease.
class MergeAccumulator {
public:
    MergeAccumulator(const MergeOperator& operation, Slice key,
                     size_t value_limit = std::numeric_limits<uint32_t>::max())
        : operation_(operation), key_(key), limit_(value_limit) {}
    bool empty() const { return empty_; }
    Slice operand() const { return View(aggregate_); }
    Status AddOlder(Slice operand, size_t output_limit = SIZE_MAX) {
        if (!operand.valid() || operand.size() > limit_)
            return Status::InvalidArgument("merge operand exceeds record limit");
        try {
            if (empty_) {
                aggregate_.clear();
                if (!operand.empty()) aggregate_.assign(operand.data(), operand.data() + operand.size());
                empty_ = false;
                return Status::OK();
            }
            scratch_.clear();
            auto status = operation_.PartialMerge(key_, operand, View(aggregate_), &scratch_);
            if (!status.ok()) return status;
            if (scratch_.size() > std::min(limit_, output_limit))
                return Status::InvalidArgument("composed operand exceeds output limit");
            aggregate_.swap(scratch_);
            return Status::OK();
        } catch (const std::bad_alloc&) { return Status::Busy("merge workspace allocation failed"); }
        catch (const std::exception& error) { return Status::IOError(std::string("merge operator threw: ") + error.what()); }
        catch (...) { return Status::IOError("merge operator threw"); }
    }
    Status Resolve(const Slice* base, std::vector<uint8_t>* value, size_t output_limit = SIZE_MAX) {
        if (!value || empty_ || (base && (!base->valid() || base->size() > limit_)))
            return Status::InvalidArgument("invalid merge resolution");
        try {
            scratch_.clear();
            auto status = operation_.FullMerge(key_, base, View(aggregate_), &scratch_);
            if (!status.ok()) return status;
            if (scratch_.size() > std::min(limit_, output_limit))
                return Status::InvalidArgument("merged value exceeds output limit");
            value->swap(scratch_);
            return Status::OK();
        } catch (const std::bad_alloc&) { return Status::Busy("merge workspace allocation failed"); }
        catch (const std::exception& error) { return Status::IOError(std::string("merge operator threw: ") + error.what()); }
        catch (...) { return Status::IOError("merge operator threw"); }
    }
private:
    static Slice View(const std::vector<uint8_t>& value) { return {value.data(), value.size()}; }
    const MergeOperator& operation_;
    Slice key_;
    size_t limit_;
    bool empty_ = true;
    std::vector<uint8_t> aggregate_, scratch_;
};
} // namespace axiom
