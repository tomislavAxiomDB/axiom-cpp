#include "column_family_registry.h"
#include "storage_io.h"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <set>
#define XXH_INLINE_ALL
#include <xxhash.h>

namespace {
void Check(bool ok) { if (!ok) std::abort(); }
using Registry = axiom::ColumnFamilyRegistry;
using Bytes = std::vector<uint8_t>;
Bytes image, temporary;
int active_fd = -1;
size_t offset = 0, read_calls = 0;
bool short_reads = false, allow_write = false;
void Store64(uint8_t* out, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) out[i] = uint8_t(value >> (8 * i));
}
bool Same(const Registry& a, const Registry& b) {
    if (a.next_id != b.next_id || a.entries.size() != b.entries.size()) return false;
    for (size_t i = 0; i < a.entries.size(); ++i) {
        const auto& x = a.entries[i]; const auto& y = b.entries[i];
        if (x.id != y.id || x.state != y.state || x.name != y.name ||
            x.merge_operator != y.merge_operator || x.compaction_filter != y.compaction_filter ||
            x.ttl_seconds != y.ttl_seconds) return false;
    }
    return true;
}
}

// In-memory file adapter for this executable only. Unexpected creation,
// mutation during Open, descriptor leaks and reads beyond EOF fail the test.
// Directory/pool persistence is covered by test_file_input_model separately.
namespace axiom::storage {
int open(const char* path, int flags, mode_t) {
    Check(active_fd == -1);
    const std::string name(path);
    if (name == "/fixture/CFREGISTRY") {
        Check((flags & O_ACCMODE) == O_RDONLY); active_fd = 77; offset = read_calls = 0;
    } else if (name == "/fixture/CFREGISTRY.tmp") {
        Check(allow_write && (flags & O_ACCMODE) == O_WRONLY && (flags & O_TRUNC));
        temporary.clear(); active_fd = 78;
    } else {
        Check(allow_write && name == "/fixture" && (flags & O_DIRECTORY)); active_fd = 79;
    }
    return active_fd;
}
int close(int fd) { Check(fd == active_fd && fd != -1); active_fd = -1; return 0; }
int fstat(int fd, struct stat* out) {
    Check(fd == 77 && fd == active_fd); *out = {}; out->st_mode = S_IFREG | 0600; out->st_size = image.size(); return 0;
}
ssize_t read(int fd, void* out, size_t bytes) {
    Check(fd == 77 && fd == active_fd && offset <= image.size());
    if (short_reads && ++read_calls % 7 == 0) { errno = EINTR; return -1; }
    const size_t count = std::min({bytes, image.size() - offset, short_reads ? size_t{17} : bytes});
    if (count) std::memcpy(out, image.data() + offset, count);
    offset += count; return count;
}
ssize_t write(int fd, const void* data, size_t bytes) {
    Check(allow_write && fd == 78 && fd == active_fd);
    const auto* first = static_cast<const uint8_t*>(data);
    temporary.insert(temporary.end(), first, first + bytes); return bytes;
}
int fsync(int fd) { Check(allow_write && fd == active_fd && (fd == 78 || fd == 79)); return 0; }
int rename(const char* from, const char* to) {
    Check(allow_write && active_fd == -1 && std::string(from) == "/fixture/CFREGISTRY.tmp" &&
          std::string(to) == "/fixture/CFREGISTRY"); image = temporary; return 0;
}
namespace fs {
directory_iterator::directory_iterator(const path&, std::error_code&) { std::abort(); }
}
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    Check(active_fd == -1);
    allow_write = false;
    image.assign(data + (size != 0), data + size);
    // Mode one repairs the current-format envelope/checksum around mutated
    // counters and entries, so exploration reaches the complete semantic reader.
    if (size && data[0] % 2 && image.size() >= 32) {
        std::memcpy(image.data(), "AXCFREG4", 8);
        Store64(image.data() + image.size() - 8, XXH3_64bits(image.data(), image.size() - 8));
    }
    const auto original = image;
    Registry sentinel("/fixture"); sentinel.next_id = 999;
    sentinel.entries = {{0, Registry::State::kLive, "unchanged", "merge", "filter", 7}};
    Registry reference = sentinel;
    auto reference_code = axiom::Status::Code::kOk;
    for (bool short_io : {false, true}) {
        short_reads = short_io;
        auto registry = sentinel;
        const auto status = registry.Open(false, false);
        Check(active_fd == -1 && image == original && (status.ok() || status.IsCorruption()));
        if (!status.ok()) Check(Same(registry, sentinel));
        if (!short_io) { reference = registry; reference_code = status.code(); }
        else Check(reference_code == status.code() && Same(reference, registry));
    }
    if (reference_code == axiom::Status::Code::kOk) {
        // Accepted state must remain usable by the public lookup and current
        // writer, and survive a complete write/read cycle without losing fields.
        Check(!reference.entries.empty() && reference.next_id <= uint64_t{UINT32_MAX} + 1);
        for (const auto& entry : reference.entries) Check(reference.Find(entry.id) == &entry);
        allow_write = true; Check(reference.Persist().ok()); allow_write = false;
        Registry reopened("/fixture"); Check(reopened.Open(false, false).ok() && Same(reference, reopened));
    }
    Check(active_fd == -1);
    return 0;
}
