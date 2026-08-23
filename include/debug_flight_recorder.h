#ifndef AXIOM_DEBUG_FLIGHT_RECORDER_H
#define AXIOM_DEBUG_FLIGHT_RECORDER_H

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <initializer_list>
#include <sstream>
#include <string>

namespace axiom {

// Numeric event vocabulary keeps the record path free of formatting and
// ownership. Snapshotting is failure-only and may format the captured PODs.
enum class DebugFlightKind : uint64_t {
    kTrlLevelBirth = 1,
    kTrlLayoutBegin,
    kTrlLayoutBuildAbort,
    kTrlLayoutCommit,
    kTrlLayoutAbort,
    kTrlGovernorAction,
    kDbMergeClaim,
    kDbMergeOutputAllocated,
    kDbMergeUnclaim,
    kDbRouteRetirementBegin,
    kDbRouteRetirementComplete,
    kDbMergeCommit,
    kDbGeometricLevelBirth,
    kDbMetadataPublish,
    kDbMetadataRetire,
};

inline const char* DebugFlightKindName(DebugFlightKind kind) {
    switch (kind) {
        case DebugFlightKind::kTrlLevelBirth: return "trl-level-birth";
        case DebugFlightKind::kTrlLayoutBegin: return "trl-layout-begin";
        case DebugFlightKind::kTrlLayoutBuildAbort: return "trl-layout-build-abort";
        case DebugFlightKind::kTrlLayoutCommit: return "trl-layout-commit";
        case DebugFlightKind::kTrlLayoutAbort: return "trl-layout-abort";
        case DebugFlightKind::kTrlGovernorAction: return "trl-governor-action";
        case DebugFlightKind::kDbMergeClaim: return "db-merge-claim";
        case DebugFlightKind::kDbMergeOutputAllocated: return "db-merge-output-allocated";
        case DebugFlightKind::kDbMergeUnclaim: return "db-merge-unclaim";
        case DebugFlightKind::kDbRouteRetirementBegin: return "db-route-retirement-begin";
        case DebugFlightKind::kDbRouteRetirementComplete: return "db-route-retirement-complete";
        case DebugFlightKind::kDbMergeCommit: return "db-merge-commit";
        case DebugFlightKind::kDbGeometricLevelBirth: return "db-geometric-level-birth";
        case DebugFlightKind::kDbMetadataPublish: return "db-metadata-publish";
        case DebugFlightKind::kDbMetadataRetire: return "db-metadata-retire";
    }
    return "unknown";
}

// Bounded multi-writer flight recorder. The observation path performs no
// allocation, formatting, locking, or blocking operation. Every payload word
// is atomic so a failure snapshot racing a writer has no C++ data race; the
// per-slot stamp lets the snapshot reject an incomplete or overwritten event.
class DebugFlightRecorder {
public:
    static constexpr size_t kStorageCapacity = 256;
    static constexpr size_t kMaxFields = 16;

    explicit DebugFlightRecorder(size_t capacity = kStorageCapacity)
        : capacity_(capacity == 0 || capacity > kStorageCapacity
                        ? kStorageCapacity
                        : capacity) {
        for (Slot& slot : slots_) {
            slot.stamp.store(0, std::memory_order_relaxed);
            slot.mono_ns.store(0, std::memory_order_relaxed);
            slot.kind.store(0, std::memory_order_relaxed);
            slot.field_count.store(0, std::memory_order_relaxed);
            for (auto& field : slot.fields)
                field.store(0, std::memory_order_relaxed);
        }
    }

    void Record(DebugFlightKind kind,
                std::initializer_list<uint64_t> fields = {}) noexcept {
        Record(kind, fields.begin(), fields.size());
    }

    void Record(DebugFlightKind kind, const uint64_t* fields,
                size_t field_count) noexcept {
        const uint64_t sequence =
            next_sequence_.fetch_add(1, std::memory_order_relaxed);
        Slot& slot = slots_[sequence % capacity_];
        const uint64_t generation = sequence + 1;
        slot.stamp.store((generation << 1) | 1u, std::memory_order_release);
        slot.mono_ns.store(MonotonicNanos(), std::memory_order_relaxed);
        slot.kind.store(static_cast<uint64_t>(kind), std::memory_order_relaxed);
        const size_t count =
            field_count < kMaxFields ? field_count : kMaxFields;
        slot.field_count.store(count, std::memory_order_relaxed);
        for (size_t index = 0; index < count; ++index)
            slot.fields[index].store(fields[index], std::memory_order_relaxed);
        slot.stamp.store(generation << 1, std::memory_order_release);
    }

    std::string Snapshot(const char* label) const {
        std::ostringstream os;
        const uint64_t end = next_sequence_.load(std::memory_order_acquire);
        const uint64_t begin = end > capacity_ ? end - capacity_ : 0;
        os << label << " claimed_events=" << (end - begin);
        for (uint64_t sequence = begin; sequence < end; ++sequence) {
            const Slot& slot = slots_[sequence % capacity_];
            const uint64_t wanted_stamp = (sequence + 1) << 1;
            if (slot.stamp.load(std::memory_order_acquire) != wanted_stamp)
                continue;
            const uint64_t mono_ns =
                slot.mono_ns.load(std::memory_order_relaxed);
            const auto kind = static_cast<DebugFlightKind>(
                slot.kind.load(std::memory_order_relaxed));
            const size_t count = static_cast<size_t>(
                slot.field_count.load(std::memory_order_relaxed));
            std::array<uint64_t, kMaxFields> fields{};
            for (size_t i = 0; i < count && i < fields.size(); ++i)
                fields[i] = slot.fields[i].load(std::memory_order_relaxed);
            if (slot.stamp.load(std::memory_order_acquire) != wanted_stamp)
                continue;
            os << "\n  #" << sequence << " mono=" << std::fixed
               << std::setprecision(6)
               << static_cast<double>(mono_ns) / 1e9 << ' '
               << DebugFlightKindName(kind);
            for (size_t i = 0; i < count && i < fields.size(); ++i)
                os << " f" << i << '=' << fields[i];
        }
        return os.str();
    }

private:
    struct Slot {
        std::atomic<uint64_t> stamp;
        std::atomic<uint64_t> mono_ns;
        std::atomic<uint64_t> kind;
        std::atomic<uint64_t> field_count;
        std::array<std::atomic<uint64_t>, kMaxFields> fields;
    };

    static uint64_t MonotonicNanos() noexcept {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
    }

    const size_t capacity_;
    std::array<Slot, kStorageCapacity> slots_;
    std::atomic<uint64_t> next_sequence_{0};
};

}  // namespace axiom

#endif  // AXIOM_DEBUG_FLIGHT_RECORDER_H
