#pragma once

#include <stdexcept>
#include <string_view>

namespace axiom {

// Runtime policy only. Neither mode changes the durable layout or the
// publication/recovery contract. Select once, before any workers start.
enum class OptionalCompactionMode { kLegacy, kPaced };

inline const char* OptionalCompactionModeName(OptionalCompactionMode mode) {
    switch (mode) {
    case OptionalCompactionMode::kLegacy: return "legacy";
    case OptionalCompactionMode::kPaced: return "paced";
    }
    throw std::invalid_argument("invalid optional_compaction_mode");
}

inline OptionalCompactionMode ParseOptionalCompactionMode(std::string_view value) {
    if (value == "legacy") return OptionalCompactionMode::kLegacy;
    if (value == "paced") return OptionalCompactionMode::kPaced;
    throw std::invalid_argument("AXIOM_OPTIONAL_COMPACTION_MODE must be legacy or paced");
}

enum class OptionalCompactionEscape { kNone, kClose, kFeeder, kGeometry, kLegacyMaintenance };

inline OptionalCompactionEscape OptionalCompactionProgressEscape(
    OptionalCompactionMode mode, bool closing, bool geometry, bool feeder,
    bool other_merge, bool flush_backlog) {
    if (closing) return OptionalCompactionEscape::kClose;
    if (mode == OptionalCompactionMode::kLegacy && (other_merge || flush_backlog))
        return OptionalCompactionEscape::kLegacyMaintenance;
    if (mode == OptionalCompactionMode::kPaced && geometry)
        return OptionalCompactionEscape::kGeometry;
    if (feeder) return OptionalCompactionEscape::kFeeder;
    return OptionalCompactionEscape::kNone;
}

} // namespace axiom
