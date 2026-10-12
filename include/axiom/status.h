#pragma once

#include <string>
#include <system_error>
#include <utility>

namespace axiom {

class Status {
public:
    enum class Code {
        kOk, kNotFound, kCorruption, kIOError, kInvalidArgument, kBusy,
        kTimedOut, kAborted, kIncomplete, kShutdownInProgress, kNotSupported
    };
    Status() = default;
    Status(Code code, std::string message = {}) : code_(code), message_(std::move(message)) {}
    static Status OK() { return {}; }
    static Status NotFound(std::string text = {}) { return {Code::kNotFound, std::move(text)}; }
    static Status Corruption(std::string text) { return {Code::kCorruption, std::move(text)}; }
    static Status IOError(std::string text) { return {Code::kIOError, std::move(text)}; }
    static Status InvalidArgument(std::string text) { return {Code::kInvalidArgument, std::move(text)}; }
    static Status Busy(std::string text) { return {Code::kBusy, std::move(text)}; }
    static Status TimedOut(std::string text) { return {Code::kTimedOut, std::move(text)}; }
    static Status Aborted(std::string text) { return {Code::kAborted, std::move(text)}; }
    static Status Incomplete(std::string text) { return {Code::kIncomplete, std::move(text)}; }
    static Status ShutdownInProgress(std::string text) { return {Code::kShutdownInProgress, std::move(text)}; }
    static Status NotSupported(std::string text) { return {Code::kNotSupported, std::move(text)}; }

    bool ok() const { return code_ == Code::kOk; }
    bool IsNotFound() const { return code_ == Code::kNotFound; }
    bool IsCorruption() const { return code_ == Code::kCorruption; }
    bool IsIOError() const { return code_ == Code::kIOError; }
    bool IsInvalidArgument() const { return code_ == Code::kInvalidArgument; }
    bool IsBusy() const { return code_ == Code::kBusy; }
    bool IsTimedOut() const { return code_ == Code::kTimedOut; }
    bool IsNotSupported() const { return code_ == Code::kNotSupported; }
    Code code() const { return code_; }
    const std::string& message() const { return message_; }
    std::string ToString() const {
        static constexpr const char* names[] = {
            "OK", "NotFound", "Corruption", "IOError", "InvalidArgument", "Busy",
            "TimedOut", "Aborted", "Incomplete", "ShutdownInProgress", "NotSupported"
        };
        const auto code = static_cast<unsigned>(code_);
        const char* name = code < sizeof(names) / sizeof(names[0]) ? names[code] : "Unknown";
        return message_.empty() ? name : std::string(name) + ": " + message_;
    }
    static Status FromError(const std::error_code& error) {
        if (!error) return {};
        if (error == std::errc::illegal_byte_sequence) return Corruption(error.message());
        if (error == std::errc::invalid_argument || error == std::errc::value_too_large)
            return InvalidArgument(error.message());
        if (error == std::errc::resource_unavailable_try_again || error == std::errc::device_or_resource_busy)
            return Busy(error.message());
        if (error == std::errc::timed_out) return TimedOut(error.message());
        if (error == std::errc::operation_not_supported) return NotSupported(error.message());
        if (error == std::errc::operation_canceled) return Aborted(error.message());
        if (error == std::errc::operation_in_progress) return Incomplete(error.message());
        return IOError(error.message());
    }

private:
    Code code_ = Code::kOk;
    std::string message_;
};

}  // namespace axiom
