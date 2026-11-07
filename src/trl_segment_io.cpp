#include "trl_segment_io.h"
#include "storage_io.h"

#include "io_retry.h"
#include "trl_map.h"

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <unistd.h>
#include <vector>
#include <zstd.h>
#include <zstd_errors.h>

namespace axiom {
namespace {
void PublishSegmentFailure(IoRetryContext* owner, IoRetryContext* invocation, int failure) {
    owner->BeginFailure(failure);
    if (invocation && invocation != owner) invocation->BeginFailure(failure);
}
[[noreturn]] void SegmentTerminal(IoRetryContext* owner, IoRetryContext* invocation,
                                int failure, const char* site) {
    PublishSegmentFailure(owner, invocation, failure);
    FailIoTerminal(failure, site);
}
[[noreturn]] void SegmentInvariant(IoRetryContext* owner, IoRetryContext* invocation,
                                 const char* site) {
    PublishSegmentFailure(owner, invocation, EILSEQ);
    FailInvariant(site);
}
} // namespace

bool WriteSstableTrlSegment(TRLMap* trl_map,
                            const std::string& data_directory,
                            const std::string& segment_id,
                            int zstd_compression_level,
                            std::error_code& error,
                            IoRetryContext* standalone_owner) {
    (void)error;
    if (trl_map == nullptr) return true;
    std::optional<IoRetryContext> local_owner;
    IoRetryContext* owner = trl_map->IoRetryOwner();
    if (!owner) owner = standalone_owner;
    if (!owner) {
        local_owner.emplace();
        local_owner->SetDiagnostics(trl_map->Diagnostics());
        owner = &*local_owner;
    }
    IoRetryScope retry_scope(owner,
        owner == current_io_retry_context ? current_io_retry_job : nullptr);
    DiagnosticScope diagnostic_scope(trl_map->Diagnostics());

    // The map owns the detached witness. An explicitly supplied invocation
    // can separately own accepted siblings (standalone compaction does this).
    // Publish to both before throwing into any caller-owned drain. Ambient TLS
    // alone is never evidence that a different database owns this operation.
    try {
    const auto codec_failure = [&](size_t result, const char* site, size_t input_bytes) {
        const bool encoded = ZSTD_isError(result);
        const auto code = encoded ? ZSTD_getErrorCode(result) : ZSTD_error_no_error;
        LogCurrentDiagnostic(LogLevel::Error, "routing", [&](std::ostream& log) {
            log << "[trl-segment] " << site << " failed for " << segment_id
                << " input_bytes=" << input_bytes << " result=" << result
                << " codec=" << (encoded ? ZSTD_getErrorName(result) : "invalid bound/result") << '\n';
        });
        if (code == ZSTD_error_memory_allocation)
            SegmentTerminal(owner, standalone_owner, ENOMEM, site);
        if (code == ZSTD_error_srcSize_wrong || input_bytes >= ZSTD_MAX_INPUT_SIZE)
            SegmentTerminal(owner, standalone_owner, EOVERFLOW, site);
        SegmentInvariant(owner, standalone_owner, site);
    };
    MmapLargeVector<uint8_t> raw = trl_map->TakeSstableSegment(segment_id);
    owner->NotifyForTesting("trl-witness-taken");
    const size_t max_compressed = ZSTD_compressBound(raw.size());
    // compressBound returns encoded errors for unsupported source lengths.
    // Never interpret one as an enormous allocation request.
    if (max_compressed == 0 || ZSTD_isError(max_compressed))
        codec_failure(max_compressed, "trl-compress-bound", raw.size());
    MmapLargeVector<uint8_t> compressed(
        max_compressed, MmapLargeAllocator<uint8_t>("axiom-trl-work"));
    // Compress even an empty segment.  A valid empty Zstd frame is
    // distinguishable from a torn/truncated zero-byte sidecar at recovery.
    static constexpr uint8_t kEmptyInput = 0;
    const size_t compressed_size = ZSTD_compress(
        compressed.data(), max_compressed,
        raw.empty() ? &kEmptyInput : raw.data(), raw.size(),
        zstd_compression_level);
    if (ZSTD_isError(compressed_size) || compressed_size == 0 || compressed_size > max_compressed)
        codec_failure(compressed_size, "trl-compress", raw.size());
    compressed.resize(compressed_size);

    const std::string path = data_directory + "/" + segment_id + ".trl";
    for (uint64_t attempt = 0;;) {
        int saved_errno = 0;
        do {
            if (InjectIoFailure("trl-write")) {
                saved_errno = errno ? errno : EIO;
                break;
            }
            const int fd = axiom::storage::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0) {
                saved_errno = errno ? errno : EIO;
                break;
            }
            size_t off = 0;
            while (off < compressed.size()) {
                const ssize_t nw = axiom::storage::write(fd, compressed.data() + off,
                                         compressed.size() - off);
                if (nw < 0) {
                    if (errno == EINTR) continue;
                    saved_errno = errno ? errno : EIO;
                    break;
                }
                if (nw == 0) {
                    saved_errno = EIO;
                    break;
                }
                off += static_cast<size_t>(nw);
            }
            if (saved_errno != 0) {
                axiom::storage::close(fd);
                break;
            }
            if (axiom::storage::fsync(fd) < 0) {
                saved_errno = errno ? errno : EIO;
                axiom::storage::close(fd);
                break;
            }
            axiom::storage::close(fd);
        } while (false);

        if (saved_errno == 0) return true;
        if (IoErrnoIsBug(saved_errno)) {
            axiom::LogCurrentDiagnostic(axiom::LogLevel::Error, "routing", [&](std::ostream& log) {
                log << "[trl-segment] FATAL bug-class errno=" << saved_errno
                          << " writing " << path << std::endl;
            });
            SegmentInvariant(owner, standalone_owner, "trl-write-bug-errno");
        }
        // Rewrite the entire file after an environmental refusal.  Retrying
        // only fsync is unsafe after the kernel has discarded dirty pages.
        IoRetryBackoff("trl-write", saved_errno, ++attempt,
                       data_directory.c_str());
    }
    } catch (const IoShutdownError& failure) {
        PublishSegmentFailure(owner, standalone_owner, failure.code().value());
        throw;
    } catch (const std::bad_array_new_length&) {
        SegmentTerminal(owner, standalone_owner, EOVERFLOW, "trl-witness-allocation-size");
    } catch (const std::bad_alloc&) {
        SegmentTerminal(owner, standalone_owner, ENOMEM, "trl-witness-allocation");
    } catch (const std::length_error&) {
        SegmentTerminal(owner, standalone_owner, EOVERFLOW, "trl-witness-length");
    }
}

}  // namespace axiom
