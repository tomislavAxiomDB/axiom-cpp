#include "power_loss_overlay.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

extern "C" ssize_t __real_pwrite(int, const void*, size_t, off_t);
extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" int __real_fsync(int);
extern "C" int __real_fdatasync(int);

namespace power_loss {
namespace {
constexpr size_t page_bytes = 4096;
using Page = std::array<unsigned char, page_bytes>;
using Identity = std::pair<dev_t, ino_t>;
struct File {
    int fd = -1;
    off_t durable_size = 0;
    std::map<off_t, Page> before;
    std::set<off_t> data_pages;
};
std::mutex gate;
bool armed = false;
bool require_data_loss = false;
thread_local bool data_write = false;
std::string prefix, mode;
unsigned boundary = 0, dirty_syncs = 0;
uint64_t random_state = 0;
int receipt = -1;
std::map<Identity, std::string> allowed;
std::map<Identity, File> files;

[[noreturn]] void Fail(const char* message) {
    // A missing coverage boundary is a harness failure, never a recovery pass.
    __real_write(STDERR_FILENO, message, std::strlen(message));
    ::_exit(87);
}
uint64_t Random() {
    random_state += 0x9e3779b97f4a7c15ull;
    auto value = random_state;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
    return value ^ (value >> 31);
}
std::string Path(int fd) {
    std::array<char, 4096> path{};
    const auto count = ::readlink(("/proc/self/fd/" + std::to_string(fd)).c_str(), path.data(), path.size());
    if (count <= 0 || size_t(count) == path.size()) Fail("overlay could not identify descriptor\n");
    return {path.data(), size_t(count)};
}
File* Find(int fd) {
    if (!armed) return nullptr;
    struct stat info{};
    if (::fstat(fd, &info) != 0) return nullptr;
    if (!S_ISREG(info.st_mode)) return nullptr;
    const Identity id{info.st_dev, info.st_ino};
    auto found = files.find(id);
    if (found != files.end()) return &found->second;
    const auto path = Path(fd);
    if (path.compare(0, prefix.size(), prefix) != 0) return nullptr;
    if (!allowed.count(id)) Fail("overlay encountered a new file; namespace persistence is outside this fixture\n");
    // A separate buffered descriptor reads/writes arbitrary before-image spans
    // even when the real pool descriptor uses O_DIRECT or the WAL is write-only.
    File file;
    file.fd = ::open(("/proc/self/fd/" + std::to_string(fd)).c_str(), O_RDWR | O_CLOEXEC);
    if (file.fd < 0) Fail("overlay could not retain physical descriptor\n");
    file.durable_size = info.st_size;
    return &files.emplace(id, std::move(file)).first->second;
}
Page Read(int fd, off_t offset) {
    Page page{}; size_t done = 0;
    while (done < page.size()) {
        const auto count = ::pread(fd, page.data()+done, page.size()-done, offset+done);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) Fail("overlay before-image read failed\n");
        if (!count) break;
        done += size_t(count);
    }
    return page;
}
void Write(int fd, const Page& page, off_t offset) {
    size_t done = 0;
    while (done < page.size()) {
        const auto count = __real_pwrite(fd, page.data()+done, page.size()-done, offset+done);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) Fail("overlay restore failed\n");
        done += size_t(count);
    }
}
void Capture(File& file, size_t bytes, off_t offset) {
    if (offset < 0 || bytes > size_t(INT64_MAX - offset)) Fail("overlay write outside representable range\n");
    if (!bytes) return;
    for (off_t at = offset / page_bytes * page_bytes; at < offset + off_t(bytes); at += page_bytes) {
        if (!file.before.count(at)) file.before.emplace(at, Read(file.fd, at));
        if (data_write) file.data_pages.insert(at);
    }
}
[[noreturn]] void Crash() {
    size_t pending_pages = 0, changed_pages = 0, restored_pages = 0;
    size_t changed_data_pages = 0, restored_data_pages = 0;
    bool tore = false;
    for (auto& [id, file] : files) {
        (void)id;
        struct stat info{}; if (::fstat(file.fd, &info)) Fail("overlay crash fstat failed\n");
        for (const auto& [offset, before] : file.before) {
            ++pending_pages;
            auto current = Read(file.fd, offset);
            if (current == before) continue;
            ++changed_pages;
            const bool is_data = file.data_pages.count(offset) != 0;
            changed_data_pages += is_data;
            if (mode == "drop" || (mode == "subset" &&
                ((require_data_loss && is_data && !restored_data_pages) ||
                 (changed_pages != 2 && ((Random() & 1) || !restored_pages))))) {
                Write(file.fd, before, offset); ++restored_pages;
                restored_data_pages += is_data;
            } else if (mode == "tear" && !tore && (!require_data_loss || is_data)) {
                std::vector<size_t> differences;
                for (size_t i=0; i<page_bytes; ++i) if (current[i] != before[i]) differences.push_back(i);
                if (differences.size() < 2) continue;
                const auto cut = differences[differences.size()/2];
                std::copy(before.begin()+cut, before.end(), current.begin()+cut);
                Write(file.fd, current, offset); ++restored_pages; tore = true;
                restored_data_pages += is_data;
            }
        }
        // Preserve original physical file length for page/subpage loss; a full
        // drop also discards an uncommitted extension of a Directory WAL.
        const auto size = mode == "drop" ? file.durable_size : info.st_size;
        if (::ftruncate(file.fd, size) || __real_fsync(file.fd)) Fail("overlay crash image sync failed\n");
    }
    if (!changed_pages || !restored_pages || (mode == "tear" && !tore)) Fail("overlay did not inject a real loss\n");
    if (require_data_loss && !restored_data_pages) Fail("overlay did not lose actual SST data\n");
    const std::string report = "{\"state\":\"INJECTED\",\"mode\":\""+mode+"\",\"dirty_syncs\":"+
        std::to_string(dirty_syncs)+",\"pending_pages\":"+std::to_string(pending_pages)+
        ",\"changed_pages\":"+std::to_string(changed_pages)+",\"restored_pages\":"+std::to_string(restored_pages)+
        ",\"changed_data_pages\":"+std::to_string(changed_data_pages)+
        ",\"restored_data_pages\":"+std::to_string(restored_data_pages)+"}\n";
    if (__real_write(receipt, report.data(), report.size()) != ssize_t(report.size()) || __real_fsync(receipt))
        Fail("overlay receipt failed\n");
    ::_exit(86);
}
int Sync(int fd, bool data_only) {
    std::lock_guard<std::mutex> lock(gate);
    auto* file = Find(fd);
    if (file && !file->before.empty() && (!require_data_loss || !file->data_pages.empty()) &&
        ++dirty_syncs == boundary) Crash();
    const auto result = data_only ? __real_fdatasync(fd) : __real_fsync(fd);
    if (!result && file) {
        struct stat info{}; if (::fstat(file->fd, &info)) Fail("overlay sync fstat failed\n");
        file->durable_size = info.st_size; file->before.clear(); file->data_pages.clear();
    }
    return result;
}
} // namespace
void Arm(const std::filesystem::path& root, const std::string& selected,
         unsigned selected_boundary, uint64_t seed, int receipt_fd, bool require_data) {
    std::lock_guard<std::mutex> lock(gate);
    if (armed || !selected_boundary || (selected != "drop" && selected != "subset" && selected != "tear"))
        throw std::runtime_error("invalid power-loss overlay configuration");
    prefix = std::filesystem::canonical(root).string()+"/";
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) if (entry.is_regular_file()) {
        struct stat info{}; if (::stat(entry.path().c_str(), &info)) throw std::runtime_error("overlay inventory failed");
        allowed.emplace(Identity{info.st_dev, info.st_ino}, entry.path().string());
    }
    mode=selected; boundary=selected_boundary; random_state=seed; receipt=receipt_fd;
    require_data_loss=require_data; armed=true;
}
DataWriteScope::DataWriteScope(bool data) : previous_(data_write) { data_write = data_write || data; }
DataWriteScope::~DataWriteScope() { data_write = previous_; }
} // namespace power_loss

extern "C" ssize_t __wrap_pwrite(int fd, const void* data, size_t bytes, off_t offset) {
    std::lock_guard<std::mutex> lock(power_loss::gate);
    if (auto* file = power_loss::Find(fd)) power_loss::Capture(*file, bytes, offset);
    return __real_pwrite(fd, data, bytes, offset);
}
extern "C" ssize_t __wrap_write(int fd, const void* data, size_t bytes) {
    std::lock_guard<std::mutex> lock(power_loss::gate);
    if (auto* file = power_loss::Find(fd)) {
        const int flags = ::fcntl(fd, F_GETFL); off_t offset = ::lseek(fd, 0, SEEK_CUR);
        if (flags < 0 || offset < 0) power_loss::Fail("overlay write offset unavailable\n");
        if (flags & O_APPEND) {
            struct stat info{}; if (::fstat(fd, &info)) power_loss::Fail("overlay append fstat failed\n");
            offset = info.st_size;
        }
        power_loss::Capture(*file, bytes, offset);
    }
    return __real_write(fd, data, bytes);
}
extern "C" int __wrap_fsync(int fd) { return power_loss::Sync(fd, false); }
extern "C" int __wrap_fdatasync(int fd) { return power_loss::Sync(fd, true); }
