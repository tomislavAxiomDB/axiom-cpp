#pragma once

// Opt-in, cold-path timing. No changes to I/O, retry, or durability ordering.
// Each mark reports the interval since the previous mark, with wall-clock and
// monotonic timestamps so independent instruments never align by row number.
#include <chrono>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "diagnostic.h"

namespace axiom {
class PhaseTrace {
public:
    static bool Enabled() {
        static const bool enabled = [] {
            const char* value = std::getenv("AXIOM_PHASE_TRACE");
            return value && value[0] == '1';
        }();
        return enabled;
    }

    // subject must outlive the trace (all users are function-local).
    explicit PhaseTrace(const std::string& subject)
        : subject_(subject), diagnostics_(current_diagnostic_context) {
        if (!Enabled()) return;
        origin_mono_ = previous_mono_ = MonoUs();
        origin_unix_ = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
    }

    void Mark(const char* phase, uint64_t bytes = 0) {
        if (!Enabled()) return;
        const int saved_errno = errno;
        const uint64_t now = MonoUs();
        const auto format = [&](std::ostream& log) {
          DiagnosticPrintf(log,
            "[axiom-phase] begin_unix_us=%llu end_unix_us=%llu "
            "end_mono_us=%llu elapsed_us=%llu phase=%s subject=%s bytes=%llu\n",
            static_cast<unsigned long long>(origin_unix_ + previous_mono_ - origin_mono_),
            static_cast<unsigned long long>(origin_unix_ + now - origin_mono_),
            static_cast<unsigned long long>(now),
            static_cast<unsigned long long>(now - previous_mono_),
            phase, subject_.c_str(), static_cast<unsigned long long>(bytes));
        };
        if (diagnostics_.bound()) diagnostics_.Log(LogLevel::Info, "phase", format);
        else LogCurrentDiagnostic(LogLevel::Info, "phase", format);
        // Logging overhead is not charged to the following measured interval.
        previous_mono_ = MonoUs();
        errno = saved_errno;
    }

    PhaseTrace(const PhaseTrace&) = delete;
    PhaseTrace& operator=(const PhaseTrace&) = delete;

private:
    static uint64_t MonoUs() {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    const std::string& subject_;
    DiagnosticContext diagnostics_;
    uint64_t origin_mono_ = 0, origin_unix_ = 0, previous_mono_ = 0;
};
}  // namespace axiom
