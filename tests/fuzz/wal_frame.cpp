#include "wal_frame.h"
#include "record_format.h"
#include "storage_io.h"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>

namespace {
void Check(bool value) { if (!value) std::abort(); }
std::vector<uint8_t> file_image;
unsigned open_files = 0;
constexpr int kFixtureFd = 77;
namespace frame = axiom::wal_frame;
}

// Test-only read-only logical file, linked solely into this parser executable.
// It exercises the complete production WAL reader without disk I/O per input.
// Directory/pool I/O and persisted images have separate file-input tests.
namespace axiom::storage {
int open(const char*, int flags, mode_t) {
    Check((flags & O_ACCMODE) == O_RDONLY && open_files == 0);
    ++open_files; return kFixtureFd;
}
int close(int fd) {
    Check(fd == kFixtureFd && open_files == 1); --open_files; return 0;
}
int fstat(int fd, struct stat* output) {
    Check(fd == kFixtureFd && open_files == 1);
    *output = {}; output->st_mode = S_IFREG | 0600; output->st_size = file_image.size(); return 0;
}
ssize_t pread(int fd, void* out, size_t bytes, off_t offset) {
    Check(fd == kFixtureFd && open_files == 1);
    if (offset < 0) { errno = EINVAL; return -1; }
    if (uint64_t(offset) >= file_image.size()) return 0;
    const auto count = std::min(bytes, file_image.size() - size_t(offset));
    if (count) std::memcpy(out, file_image.data() + offset, count);
    return count;
}
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    Check(open_files == 0);
    const unsigned mode = size ? data[0] % 3 : 0;
    if (mode == 0) {
        file_image.assign(data + (size != 0), data + size);
    } else {
        // Recompute checksums around arbitrary batch/point payloads so input
        // exploration reaches semantic decoding, rather than only checksum rejection.
        file_image.assign(frame::kPage, 0);
        const auto file_header = frame::Header(frame::kFileMagic, frame::kPage, 0);
        std::copy(file_header.begin(), file_header.end(), file_image.begin());
        const size_t payload = size - 1;
        const auto header = frame::Header(mode == 1 ? frame::kBatchMagic : frame::kPointMagic, payload, 1);
        file_image.insert(file_image.end(), header.begin(), header.end());
        file_image.insert(file_image.end(), data + 1, data + size);
        const auto at = file_image.size(); file_image.resize(at + frame::kTrailer);
        frame::Store64(file_image.data() + at, frame::Checksum(data + 1, payload));
    }
    const auto before = file_image;
    for (const bool tolerant : {false, true}) {
      std::array<uint64_t, 8> reference{};
      for (const size_t allowance : {size_t{0}, frame::kPage, std::max(size, frame::kPage)}) {
        uint64_t frames = 0, first = UINT64_MAX, last = 0, callback_hash = 0;
        std::array<uint64_t, 8> observed{};
        try {
            const auto result = frame::Read("input.wal", size, [&](uint64_t sequence, const axiom::WriteBatch& batch) {
                Check(batch.Count() != 0 && sequence <= axiom::kMaxRecordSequence &&
                    batch.Count() - 1 <= axiom::kMaxRecordSequence - sequence);
                axiom::WriteBatch copy;
                Check(copy.SetContents(batch.Data()).ok() && copy.Count() == batch.Count() &&
                      copy.Data().ToString() == batch.Data().ToString());
                ++frames; first = std::min(first, sequence); last = std::max(last, sequence + batch.Count() - 1);
                callback_hash = callback_hash * 1099511628211ULL ^ sequence ^
                    frame::Checksum(batch.Data().data(), batch.Data().size());
            }, tolerant, allowance);
            Check(result.frames == frames && result.first == first && result.last == last &&
                result.file_bytes == file_image.size() && result.valid_bytes <= result.file_bytes);
            observed = {0, frames, first, last, result.file_bytes, result.valid_bytes,
                        uint64_t(result.incomplete_tail), callback_hash};
        } catch (const std::system_error& error) {
            Check(error.code() == std::errc::illegal_byte_sequence);
            observed = {uint64_t(error.code().value()), frames, first, last, 0, 0, 0, callback_hash};
        }
        if (!allowance) reference = observed; else Check(observed == reference);
        Check(open_files == 0 && file_image == before);
      }
    }
    return 0;
}
