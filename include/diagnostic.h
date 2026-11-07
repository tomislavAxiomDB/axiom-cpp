#pragma once

#include "axiom/logger.h"
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace axiom {

// Borrowed by work whose owner joins it before destroying its logger/counter.
// Immutable once published to workers. There is no process-wide mutable sink.
class DiagnosticContext {
public:
    DiagnosticContext() = default;
    DiagnosticContext(Logger* logger, std::atomic<uint64_t>* failures = nullptr) noexcept
        : logger_(logger), failures_(failures), bound_(true) {}
    bool bound() const noexcept { return bound_; }
    bool Enabled(LogLevel level) const noexcept { return logger_ && logger_->Enabled(level); }
    template<class Formatter>
    void Log(LogLevel level, std::string_view component, Formatter&& format) const noexcept {
        if (!Enabled(level)) return;
        const int saved_errno = errno;
        try {
            std::ostringstream message;
            message.exceptions(std::ios::badbit | std::ios::failbit);
            errno = saved_errno;
            format(message);
            if (!logger_->Log(level, component, message.str()).ok()) Failed();
        } catch (...) { Failed(); }
        errno = saved_errno;
    }
    // Some cold diagnostics aggregate samples before emitting a final record.
    // Their preparation has the same disabled/exception/errno contract, but
    // produces no intermediate sink record and cannot change engine outcome.
    template<class Preparation>
    void Prepare(LogLevel level, Preparation&& prepare) const noexcept {
        if (!Enabled(level)) return;
        const int saved_errno = errno;
        try { prepare(); } catch (...) { Failed(); }
        errno = saved_errno;
    }
private:
    void Failed() const noexcept {
        if (failures_) failures_->fetch_add(1, std::memory_order_relaxed);
    }
    Logger* logger_ = nullptr;
    std::atomic<uint64_t>* failures_ = nullptr;
    bool bound_ = false;
};

// Standalone helpers own their default stderr sink. Database children borrow
// the explicit parent context instead, including its failure accounting.
class DiagnosticOwner {
public:
    explicit DiagnosticOwner(DiagnosticContext context = {}) { Reset(context); }
    void Reset(DiagnosticContext context) {
        owned_.reset();
        if (context.bound()) { context_ = context; return; }
        (void)CreateStderrLogger(LogLevel::Info, &owned_);
        context_ = DiagnosticContext(owned_.get());
    }
    // Escaping physical-file owners retain the sink itself. They must never
    // borrow a Database counter whose lifetime ends before the last file pin.
    void Own(std::shared_ptr<Logger> logger) noexcept {
        owned_ = std::move(logger);
        context_ = DiagnosticContext(owned_.get());
    }
    DiagnosticContext context() const noexcept { return context_; }
    template<class Formatter>
    void Log(LogLevel level, std::string_view component, Formatter&& format) const noexcept {
        context_.Log(level, component, std::forward<Formatter>(format));
    }
private:
    std::shared_ptr<Logger> owned_;
    DiagnosticContext context_;
};

// Only existing cold I/O/task scopes propagate this value. Object-owned read
// diagnostics use their explicit context, without a scope on every Get.
inline thread_local DiagnosticContext current_diagnostic_context;
class DiagnosticScope {
public:
    explicit DiagnosticScope(DiagnosticContext context) noexcept
        : previous_(current_diagnostic_context) {
        if (context.bound()) current_diagnostic_context = context;
    }
    ~DiagnosticScope() { current_diagnostic_context = previous_; }
    DiagnosticScope(const DiagnosticScope&) = delete;
    DiagnosticScope& operator=(const DiagnosticScope&) = delete;
private:
    DiagnosticContext previous_;
};

template<class Formatter>
void LogCurrentDiagnostic(LogLevel level, std::string_view component, Formatter&& format) noexcept {
    if (current_diagnostic_context.bound()) {
        current_diagnostic_context.Log(level, component, std::forward<Formatter>(format));
        return;
    }
    // Unowned standalone calls are cold diagnostic paths. Capture their own
    // stderr destination instead of retaining another database's sink.
    const int saved_errno = errno;
    try {
        DiagnosticOwner owner;
        errno = saved_errno;
        owner.Log(level, component, std::forward<Formatter>(format));
    } catch (...) {}
    errno = saved_errno;
}

// Keep existing printf-based diagnostic contracts byte-for-byte. Invoke only
// inside a guarded formatter, so disabled records evaluate no format operands.
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
inline void DiagnosticPrintf(std::ostream& output, const char* format, ...) {
    va_list arguments;
    va_start(arguments, format);
    const int count = std::vsnprintf(nullptr, 0, format, arguments);
    va_end(arguments);
    if (count < 0) throw std::runtime_error("diagnostic formatting failed");
    std::string bytes(static_cast<size_t>(count) + 1, '\0');
    va_start(arguments, format);
    const int written = std::vsnprintf(bytes.data(), bytes.size(), format, arguments);
    va_end(arguments);
    if (written != count)
        throw std::runtime_error("diagnostic formatting changed");
    output.write(bytes.data(), count);
}

} // namespace axiom
