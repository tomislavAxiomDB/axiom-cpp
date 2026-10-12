#pragma once

#include "axiom/clock.h"
#include "axiom/compaction_filter.h"
#include "axiom/merge_operator.h"
#include <cstring>

namespace axiom {
// One constant-size envelope per TTL value/operand. A composed operand retains
// only its suffix after the final expiry gap; no operand list or per-key index.
struct TtlValue {
    static constexpr size_t kHeader = 24;
    uint64_t first_write = 0, expires = 0;
    bool reset_base = false;
    Slice payload;
    static uint64_t Read64(const char* in) {
        uint64_t value = 0;
        for (unsigned i = 0; i < 8; ++i) value |= uint64_t{static_cast<uint8_t>(in[i])} << (8 * i);
        return value;
    }
    static Status Decode(Slice value, TtlValue* result) {
        if (!value.valid() || value.size() < kHeader || std::memcmp(value.data(), "TTL1", 4) ||
            static_cast<uint8_t>(value.data()[4]) > 1 || value.data()[5] || value.data()[6] || value.data()[7])
            return Status::Corruption("invalid TTL value envelope");
        *result = {Read64(value.data() + 8), Read64(value.data() + 16), value.data()[4] != 0,
                   {value.data() + kHeader, value.size() - kHeader}};
        return {};
    }
    static Status Encode(Slice payload, uint64_t first, uint64_t expires, bool reset,
                         std::vector<uint8_t>* output) {
        if (!output || !payload.valid() || payload.size() > UINT32_MAX - kHeader)
            return Status::InvalidArgument("TTL value exceeds the record format limit");
        output->resize(kHeader + payload.size());
        std::memcpy(output->data(), "TTL1", 4);
        (*output)[4] = reset; (*output)[5] = (*output)[6] = (*output)[7] = 0;
        for (unsigned i = 0; i < 8; ++i) {
            (*output)[8 + i] = static_cast<uint8_t>(first >> (8 * i));
            (*output)[16 + i] = static_cast<uint8_t>(expires >> (8 * i));
        }
        if (!payload.empty()) std::memcpy(output->data() + kHeader, payload.data(), payload.size());
        return {};
    }
    static Status Write(Slice payload, uint64_t now, uint64_t seconds, std::vector<uint8_t>* output) {
        if (seconds == 0 || seconds > (UINT64_MAX - now) / 1000000u)
            return Status::InvalidArgument("TTL expiry overflows the timestamp format");
        return Encode(payload, now, now + seconds * 1000000u, false, output);
    }
    static Status Visible(Slice value, uint64_t now, Slice* payload) {
        TtlValue decoded; const auto status = Decode(value, &decoded);
        if (!status.ok()) return status;
        if (now >= decoded.expires) return Status::NotFound();
        *payload = decoded.payload; return {};
    }
    static Status Unwrap(uint64_t now, std::vector<uint8_t>* value) {
        Slice payload; const auto status = Visible({value->data(), value->size()}, now, &payload);
        if (!status.ok()) { value->clear(); return status; }
        const size_t size = payload.size();
        if (size) std::memmove(value->data(), payload.data(), size);
        value->resize(size); return {};
    }
};

class TtlMergeOperator final : public MergeOperator {
public:
    explicit TtlMergeOperator(std::shared_ptr<const MergeOperator> operation) : operation_(std::move(operation)) {}
    const char* Name() const override { return operation_->Name(); }
    Status PartialMerge(Slice key, Slice older, Slice newer, std::vector<uint8_t>* output) const override {
        TtlValue a, b; auto status = TtlValue::Decode(older, &a);
        if (status.ok()) status = TtlValue::Decode(newer, &b);
        if (!status.ok()) return status;
        // These summaries compose associatively: an internal gap in the newer
        // suffix or the boundary gap discards the older segment and the base.
        if (b.reset_base || b.first_write >= a.expires)
            return TtlValue::Encode(b.payload, b.first_write, b.expires, true, output);
        std::vector<uint8_t> merged;
        status = operation_->PartialMerge(key, a.payload, b.payload, &merged);
        return status.ok() ? TtlValue::Encode({merged.data(), merged.size()}, a.first_write,
                                             b.expires, a.reset_base, output) : status;
    }
    Status FullMerge(Slice key, const Slice* base, Slice operand, std::vector<uint8_t>* output) const override {
        TtlValue value, op; auto status = TtlValue::Decode(operand, &op);
        if (status.ok() && base) status = TtlValue::Decode(*base, &value);
        if (!status.ok()) return status;
        const Slice* live_base = base && !op.reset_base && op.first_write < value.expires ? &value.payload : nullptr;
        std::vector<uint8_t> merged;
        status = operation_->FullMerge(key, live_base, op.payload, &merged);
        return status.ok() ? TtlValue::Encode({merged.data(), merged.size()}, op.first_write,
                                             op.expires, false, output) : status;
    }
private:
    std::shared_ptr<const MergeOperator> operation_;
};

class TtlCompactionFilter final : public CompactionFilter {
public:
    TtlCompactionFilter(std::shared_ptr<const CompactionFilter> filter, std::shared_ptr<const Clock> clock)
        : filter_(std::move(filter)), clock_(std::move(clock)) {}
    const char* Name() const override { return filter_ ? filter_->Name() : "axiom.ttl.v1"; }
    Status Filter(const Context& context, Slice key, Slice value, Decision* decision,
                  std::vector<uint8_t>* replacement) const override {
        TtlValue decoded; auto status = TtlValue::Decode(value, &decoded);
        if (!status.ok()) return status;
        if (ClockMicros(clock_) >= decoded.expires) { *decision = Decision::kRemove; return {}; }
        *decision = Decision::kKeep;
        if (!filter_) return {};
        std::vector<uint8_t> changed;
        status = filter_->Filter(context, key, decoded.payload, decision, &changed);
        if (status.ok() && *decision == Decision::kChangeValue)
            status = TtlValue::Encode({changed.data(), changed.size()}, decoded.first_write,
                                      decoded.expires, false, replacement);
        return status;
    }
private:
    std::shared_ptr<const CompactionFilter> filter_;
    std::shared_ptr<const Clock> clock_;
};
} // namespace axiom
