#include "axiom/logger.h"

#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fcntl.h>
#include <limits>
#include <mutex>
#include <pthread.h>
#include <signal.h>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

namespace axiom {
namespace {
bool Valid(LogLevel level) noexcept { return static_cast<unsigned>(level) <= static_cast<unsigned>(LogLevel::Trace); }
Status Io() { return Status::FromError({errno ? errno : EIO, std::system_category()}); }
template<class Function> Status Guard(Function&& function) noexcept {
    try { return function(); }
    catch (const std::bad_alloc&) { return {Status::Code::kIOError}; }
    catch (const std::system_error& error) {
        try { return Status::FromError(error.code()); } catch (...) { return {Status::Code::kIOError}; }
    }
    catch (...) { return {Status::Code::kIOError}; }
}
struct File {
    int fd = -1;
    explicit File(int descriptor = -1) : fd(descriptor) {}
    ~File() { if (fd >= 0) ::close(fd); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    int Release() noexcept { const int result = fd; fd = -1; return result; }
};
Status WriteBytes(int fd, std::string_view bytes, uint64_t* written = nullptr, bool* broken_pipe = nullptr) {
    while (!bytes.empty()) {
        const auto count = ::write(fd, bytes.data(), bytes.size());
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) {
            if (count == 0) errno = EIO;
            if (broken_pipe && errno == EPIPE) *broken_pipe = true;
            return Io();
        }
        if (written) *written += static_cast<uint64_t>(count);
        bytes.remove_prefix(static_cast<size_t>(count));
    }
    return {};
}
struct BlockSigpipe {
    sigset_t previous{}, signal{};
    bool active = false, already_pending = false, broken_pipe = false;
    Status Begin() {
        ::sigemptyset(&signal); ::sigaddset(&signal, SIGPIPE);
        const int error = ::pthread_sigmask(SIG_BLOCK, &signal, &previous);
        if (error) return Status::FromError({error, std::system_category()});
        active = true;
        sigset_t pending{};
        if (::sigpending(&pending) != 0) return Io();
        already_pending = ::sigismember(&pending, SIGPIPE) == 1;
        return {};
    }
    ~BlockSigpipe() {
        if (!active) return;
        if (broken_pipe && !already_pending) {
            // Consume only the signal produced by this failed write. Preserve
            // a SIGPIPE that the caller already had pending before logging.
            timespec immediate{};
            while (::sigtimedwait(&signal, nullptr, &immediate) < 0 && errno == EINTR) {}
        }
        (void)::pthread_sigmask(SIG_SETMASK, &previous, nullptr);
    }
};
bool NeedsNewline(std::string_view message) { return message.empty() || message.back() != '\n'; }
Status WriteRecord(int fd, std::string_view message, bool* broken_pipe) {
    iovec vectors[2]{{const_cast<char*>(message.data()), message.size()}, {const_cast<char*>("\n"), 1}};
    const size_t count = NeedsNewline(message) ? 2 : 1;
    for (size_t first = 0; first < count;) {
        const auto written = ::writev(fd, vectors + first, static_cast<int>(count - first));
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) {
            if (written == 0) errno = EIO;
            if (errno == EPIPE) *broken_pipe = true;
            return Io();
        }
        auto consumed = static_cast<size_t>(written);
        while (first < count && consumed >= vectors[first].iov_len) {
            consumed -= vectors[first].iov_len; ++first;
        }
        if (first < count) {
            vectors[first].iov_base = static_cast<char*>(vectors[first].iov_base) + consumed;
            vectors[first].iov_len -= consumed;
        }
    }
    return {};
}
Status Regular(int fd, uint64_t* bytes = nullptr) {
    struct stat info{};
    if (::fstat(fd, &info) != 0) return Io();
    if (!S_ISREG(info.st_mode) || info.st_size < 0) return Status::InvalidArgument("logger path must be a regular file");
    if (bytes) *bytes = static_cast<uint64_t>(info.st_size);
    return {};
}
class StderrLogger final : public Logger {
public:
    StderrLogger(LogLevel level, int fd) : Logger(level), file_(fd) {}
private:
    Status Write(LogLevel, std::string_view, std::string_view message) override {
        // Independent per-DB sinks can duplicate the same stderr descriptor.
        // Reuse stdio's existing recursive stream lock for the entire record,
        // including partial writes, without a global mutable engine logger.
        struct RecordLock {
            RecordLock() { ::flockfile(stderr); }
            ~RecordLock() { ::funlockfile(stderr); }
        } record;
        BlockSigpipe signal;
        auto status = signal.Begin();
        if (!status.ok()) return status;
        return WriteRecord(file_.fd, message, &signal.broken_pipe);
    }
    File file_;
};
class FileLogger final : public Logger {
public:
    FileLogger(const FileLoggerOptions& options, std::string name, int directory, int ownership, int file, uint64_t bytes)
        : Logger(options.maximum_level), name_(std::move(name)), directory_(directory), ownership_(ownership), file_(file),
          maximum_bytes_(options.max_file_bytes), maximum_files_(options.max_files), bytes_(bytes) {}
private:
    Status Rotate() {
        if (maximum_files_ == 1) {
            if (::ftruncate(file_.fd, 0) != 0) return Io();
            bytes_ = 0; return {};
        }
        const auto last = name_ + "." + std::to_string(maximum_files_ - 1);
        if (::unlinkat(directory_.fd, last.c_str(), 0) != 0 && errno != ENOENT) return Io();
        for (uint32_t i = maximum_files_ - 1; i > 1; --i) {
            const auto previous = name_ + "." + std::to_string(i - 1);
            const auto next = name_ + "." + std::to_string(i);
            if (::renameat(directory_.fd, previous.c_str(), directory_.fd, next.c_str()) != 0 && errno != ENOENT)
                return Io();
        }
        const auto previous = name_ + ".1";
        if (::renameat(directory_.fd, name_.c_str(), directory_.fd, previous.c_str()) != 0) return Io();
        File next(::openat(directory_.fd, name_.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600));
        if (next.fd < 0) return Io();
        const int retired = file_.fd;
        file_.fd = next.Release(); bytes_ = 0;
        if (::close(retired) != 0) return Io();
        return {};
    }
    Status Write(LogLevel, std::string_view, std::string_view message) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (failed_) return Status::IOError("logger previously failed; recreate the sink");
        if (message.size() > maximum_bytes_) return Status::InvalidArgument("log record exceeds configured file size");
        const bool newline = NeedsNewline(message);
        if (message.size() == maximum_bytes_ && newline)
            return Status::InvalidArgument("log record exceeds configured file size");
        const auto required = static_cast<uint64_t>(message.size()) + (newline ? 1 : 0);
        // Mark first so an exception during rotation cannot leave a partially
        // rotated sink writable under an incorrect byte/name accounting state.
        failed_ = true;
        auto status = bytes_ > maximum_bytes_ - required ? Rotate() : Status{};
        if (status.ok()) status = WriteBytes(file_.fd, message, &bytes_);
        if (status.ok() && newline) status = WriteBytes(file_.fd, "\n", &bytes_);
        if (status.ok()) failed_ = false;
        return status;
    }
    Status FlushSink() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (failed_) return Status::IOError("logger previously failed; recreate the sink");
        if (::fsync(file_.fd) == 0 && ::fsync(directory_.fd) == 0) return {};
        failed_ = true; return Io();
    }
    std::string name_;
    // Destruction closes the output before releasing ownership or directory.
    File directory_, ownership_, file_;
    const uint64_t maximum_bytes_;
    const uint32_t maximum_files_;
    uint64_t bytes_;
    bool failed_ = false;
    std::mutex mutex_;
};
}

const char* LogLevelName(LogLevel level) noexcept {
    switch (level) {
    case LogLevel::Error: return "ERROR";
    case LogLevel::Warn: return "WARN";
    case LogLevel::Info: return "INFO";
    case LogLevel::Debug: return "DEBUG";
    case LogLevel::Trace: return "TRACE";
    }
    return "UNKNOWN";
}
Logger::Logger(LogLevel level) : maximum_level_(level) {
    if (!Valid(level)) throw std::invalid_argument("invalid logger level");
}
bool Logger::Enabled(LogLevel level) const noexcept {
    return Valid(level) && static_cast<unsigned>(level) <= static_cast<unsigned>(maximum_level());
}
Status Logger::SetMaximumLevel(LogLevel level) noexcept {
    if (!Valid(level)) return {Status::Code::kInvalidArgument};
    maximum_level_.store(level, std::memory_order_relaxed);
    return {};
}
Status Logger::Log(LogLevel level, std::string_view component, std::string_view message) noexcept {
    auto status = Guard([&]() -> Status {
        if (!Valid(level)) return Status::InvalidArgument("invalid log level");
        return Enabled(level) ? Write(level, component, message) : Status{};
    });
    if (!status.ok()) failures_.fetch_add(1, std::memory_order_relaxed);
    return status;
}
Status Logger::Flush() noexcept {
    auto status = Guard([&] { return FlushSink(); });
    if (!status.ok()) failures_.fetch_add(1, std::memory_order_relaxed);
    return status;
}
Status CreateStderrLogger(LogLevel level, std::shared_ptr<Logger>* output) {
    if (!output) return Status::InvalidArgument("null logger output");
    output->reset();
    return Guard([&]() -> Status {
        if (!Valid(level)) return Status::InvalidArgument("invalid logger level");
        File descriptor(::fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 0));
        if (descriptor.fd < 0) return Io();
        auto logger = std::make_shared<StderrLogger>(level, descriptor.fd);
        descriptor.Release(); *output = std::move(logger); return {};
    });
}
Status CreateRotatingFileLogger(const FileLoggerOptions& options, std::shared_ptr<Logger>* output) {
    if (!output) return Status::InvalidArgument("null logger output");
    output->reset();
    return Guard([&]() -> Status {
        if (options.path.empty() || options.path.find('\0') != std::string::npos || !Valid(options.maximum_level) ||
            !options.max_files || !options.max_file_bytes || options.max_file_bytes > uint64_t(std::numeric_limits<off_t>::max()))
            return Status::InvalidArgument("invalid explicit file logger configuration");
        const std::filesystem::path path(options.path);
        if (!path.is_absolute() || path.filename().empty() || path.filename() == "." || path.filename() == "..")
            return Status::InvalidArgument("logger path must be absolute and name a file");
        const auto parent = path.parent_path().string(), name = path.filename().string();
        File directory(::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        if (directory.fd < 0) return Io();
        const auto lock_name = name + ".lock";
        File ownership(::openat(directory.fd, lock_name.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600));
        if (ownership.fd < 0) return Io();
        auto status = Regular(ownership.fd); if (!status.ok()) return status;
        if (::flock(ownership.fd, LOCK_EX | LOCK_NB) != 0) {
            if (errno == EWOULDBLOCK || errno == EAGAIN) return Status::Busy("logger destination already owned");
            return Io();
        }
        File file(::openat(directory.fd, name.c_str(), O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600));
        if (file.fd < 0) return Io();
        uint64_t bytes = 0;
        status = Regular(file.fd, &bytes); if (!status.ok()) return status;
        if (bytes > options.max_file_bytes) return Status::InvalidArgument("existing log exceeds configured file size");
        auto logger = std::make_shared<FileLogger>(options, name, directory.fd, ownership.fd, file.fd, bytes);
        directory.Release(); ownership.Release(); file.Release();
        *output = std::move(logger); return {};
    });
}
} // namespace axiom
