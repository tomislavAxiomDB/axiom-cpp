#include "trl_segment_io.h"
#include "storage_io.h"

#include "io_retry.h"
#include "trl_map.h"

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <unistd.h>
#include <vector>
#include <zstd.h>

namespace axiom {

bool WriteSstableTrlSegment(TRLMap* trl_map,
                            const std::string& data_directory,
                            const std::string& segment_id,
                            int zstd_compression_level,
                            std::error_code& error) {
    (void)error;
    if (trl_map == nullptr) return true;

    MmapLargeVector<uint8_t> raw = trl_map->TakeSstableSegment(segment_id);
    const size_t max_compressed = ZSTD_compressBound(raw.size());
    if (max_compressed == 0) {
        std::cerr << "[trl-segment] FATAL: ZSTD_compressBound == 0 for "
                  << segment_id << std::endl;
        std::abort();
    }
    MmapLargeVector<uint8_t> compressed(
        max_compressed, MmapLargeAllocator<uint8_t>("axiom-trl-work"));
    // Compress even an empty segment.  A valid empty Zstd frame is
    // distinguishable from a torn/truncated zero-byte sidecar at recovery.
    static constexpr uint8_t kEmptyInput = 0;
    const size_t compressed_size = ZSTD_compress(
        compressed.data(), max_compressed,
        raw.empty() ? &kEmptyInput : raw.data(), raw.size(),
        zstd_compression_level);
    if (ZSTD_isError(compressed_size)) {
        std::cerr << "[trl-segment] FATAL: ZSTD_compress failed for "
                  << segment_id << ": " << ZSTD_getErrorName(compressed_size)
                  << std::endl;
        std::abort();
    }
    compressed.resize(compressed_size);

    const std::string path = data_directory + "/" + segment_id + ".trl";
    for (uint64_t attempt = 0;;) {
        int saved_errno = 0;
        do {
            if (InjectIoFailure("trl-write")) {
                saved_errno = EIO;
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
            std::cerr << "[trl-segment] FATAL bug-class errno=" << saved_errno
                      << " writing " << path << std::endl;
            std::abort();
        }
        // Rewrite the entire file after an environmental refusal.  Retrying
        // only fsync is unsafe after the kernel has discarded dirty pages.
        IoRetryBackoff("trl-write", saved_errno, ++attempt,
                       data_directory.c_str());
    }
}

}  // namespace axiom
