#pragma once

#include "io_retry.h"
#include "storage_io.h"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <string>
#include <system_error>
#include <utility>

namespace axiom::detail {

// These helpers retain the current flush's state. They never retry routing,
// generation registration, or the enclosing producer after a refusal.
inline void FlushIoBackoff(const char* site, int error, uint64_t attempt,
                           const char* path = nullptr) {
    if (IoErrnoIsBug(error)) {
        LogCurrentDiagnostic(LogLevel::Error, "flush", [&](std::ostream& log) {
            log << '[' << site << "] FATAL bug-class errno=" << error << '\n';
        });
        std::abort();
    }
    IoRetryBackoff(site, error ? error : EIO, attempt, path);
}

inline int OpenFlushFile(const std::string& path, int flags, const char* site) {
    for (uint64_t attempt = 0;;) {
        const int fd = InjectIoFailure(site) ? -1
            : storage::open(path.c_str(), flags, 0644);
        if (fd >= 0) return fd;
        const int error = errno ? errno : EIO;
        if (error == EINTR) continue;
        // O_EXCL protects another lane's or an authoritative run's identity.
        // An overlap is not an environmental retry of our private file.
        if ((flags & O_EXCL) && error == EEXIST)
            throw std::system_error(error, std::system_category(), path);
        FlushIoBackoff(site, error, ++attempt, path.c_str());
    }
}

class FlushBufferedWriteError : public std::system_error {
public:
    FlushBufferedWriteError(int error, const char* site)
        : std::system_error(error, std::system_category()), site_(site) {}
    const char* site() const noexcept { return site_; }
private:
    const char* site_;
};

// One buffered attempt. Even a write error can report earlier lost writeback;
// the caller must reconstruct the complete image, not just resume its suffix.
inline void WriteFlushBytes(int fd, const uint8_t* data, size_t bytes,
                            const char* site) {
    while (bytes != 0) {
        const ssize_t written = InjectIoFailure(site) ? -1
            : storage::write(fd, data, bytes);
        if (written > 0) {
            data += static_cast<size_t>(written);
            bytes -= static_cast<size_t>(written);
            continue;
        }
        const int error = written < 0 ? (errno ? errno : EIO) : EIO;
        if (error == EINTR) continue;
        if (IoErrnoIsBug(error)) FlushIoBackoff(site, error, 1);
        throw FlushBufferedWriteError(error, site);
    }
}

template<class Rewrite>
void RewriteFlushBuffered(int& fd, const std::string& path, Rewrite&& rewrite) {
    for (uint64_t attempt = 0;;) {
        // The descriptor is private and has no queued borrowers. Never retry
        // close on an ambiguous Linux close result; reopen a new descriptor.
        (void)storage::close(std::exchange(fd, -1));
        fd = OpenFlushFile(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
                           "flush-metadata-reopen");
        try {
            rewrite(fd);
            return;
        } catch (const FlushBufferedWriteError& error) {
            FlushIoBackoff(error.site(), error.code().value(), ++attempt, path.c_str());
        }
    }
}

template<class Append, class Rewrite>
void AppendFlushBuffered(int& fd, const std::string& path,
                         Append&& append, Rewrite&& rewrite) {
    try {
        append(fd);
    } catch (const FlushBufferedWriteError& error) {
        FlushIoBackoff(error.site(), error.code().value(), 1, path.c_str());
        RewriteFlushBuffered(fd, path, std::forward<Rewrite>(rewrite));
    }
}

// The complete data or namespace image is no longer retained here. A failed
// fsync can consume a writeback error; a later successful barrier cannot prove
// durability. Stop publication and preserve the sources for reopen instead.
inline void SyncUnreplayableFile(int fd, const char* site) {
    for (;;) {
        if (!InjectIoFailure(site) && storage::fsync(fd) == 0) return;
        const int error = errno ? errno : EIO;
        if (error == EINTR) continue;
        if (IoErrnoIsBug(error)) FlushIoBackoff(site, error, 1);
        FailIoDurability(error, site);
    }
}

inline void CloseUnreplayableFile(int& fd, const char* site) {
    const int closing = std::exchange(fd, -1);
    if (closing >= 0 && storage::close(closing) != 0)
        FailIoDurability(errno ? errno : EIO, site);
}

// A failed buffered fsync can discard dirty pages. Recreate the whole image
// from its retained authoritative bytes before asking for durability again.
// Normal successful barriers preserve the existing incremental write path.
template<class Rewrite>
void SyncFlushBuffered(int& fd, const std::string& path, const char* site,
                       Rewrite&& rewrite) {
    for (uint64_t attempt = 0;;) {
        if (!InjectIoFailure(site) && storage::fsync(fd) == 0) return;
        const int error = errno ? errno : EIO;
        if (error == EINTR) continue;
        FlushIoBackoff(site, error, ++attempt, path.c_str());
        RewriteFlushBuffered(fd, path, rewrite);
    }
}

// Metadata encoders can also refuse malformed in-memory inputs. Preserve
// those errors instead of disguising a contract failure as a storage retry.
inline bool FlushMetadataContractError(const std::error_code& error) {
    return error == std::errc::invalid_argument ||
        error == std::errc::illegal_byte_sequence ||
        error == std::errc::operation_not_supported ||
        error == std::errc::value_too_large;
}

template<class Publish>
std::error_code PublishFlushMetadata(const char* site, const std::string& path,
                                    Publish&& publish) {
    for (uint64_t attempt = 0;;) {
        const std::error_code error = InjectIoFailure(site)
            ? std::error_code(errno ? errno : EIO, std::system_category())
            : publish();
        if (!error || FlushMetadataContractError(error)) return error;
        FlushIoBackoff(site, error.value(), ++attempt, path.c_str());
    }
}

}  // namespace axiom::detail
