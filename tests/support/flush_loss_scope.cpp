// Test executable only. Preserve the real storage implementation while labeling
// SST writes before its logical descriptors become physical pool offsets.
#include "power_loss_overlay.h"
#include <fcntl.h>
#include <mutex>
#include <set>
#include <string>
#include <sys/types.h>

extern "C" int __real__ZN5axiom7storage4openEPKcij(const char*, int, mode_t);
extern "C" int __real__ZN5axiom7storage5closeEi(int);
extern "C" ssize_t __real__ZN5axiom7storage5writeEiPKvm(int, const void*, size_t);
extern "C" ssize_t __real__ZN5axiom7storage6pwriteEiPKvml(int, const void*, size_t, off_t);

namespace {
std::mutex descriptors_mutex;
std::set<int> data_descriptors;
bool IsData(int fd) {
    std::lock_guard<std::mutex> lock(descriptors_mutex);
    return data_descriptors.count(fd) != 0;
}
}

extern "C" int __wrap__ZN5axiom7storage4openEPKcij(const char* path, int flags, mode_t mode) {
    const int fd = __real__ZN5axiom7storage4openEPKcij(path, flags, mode);
    if (fd >= 0) {
        const std::string name(path);
        std::lock_guard<std::mutex> lock(descriptors_mutex);
        data_descriptors.erase(fd);
        if (name.size() >= 4 && name.compare(name.size() - 4, 4, ".sst") == 0 &&
            (flags & O_ACCMODE) != O_RDONLY)
            data_descriptors.insert(fd);
    }
    return fd;
}
extern "C" int __wrap__ZN5axiom7storage5closeEi(int fd) {
    {
        std::lock_guard<std::mutex> lock(descriptors_mutex);
        data_descriptors.erase(fd);
    }
    return __real__ZN5axiom7storage5closeEi(fd);
}
extern "C" ssize_t __wrap__ZN5axiom7storage5writeEiPKvm(int fd, const void* data, size_t bytes) {
    power_loss::DataWriteScope scope(IsData(fd));
    return __real__ZN5axiom7storage5writeEiPKvm(fd, data, bytes);
}
extern "C" ssize_t __wrap__ZN5axiom7storage6pwriteEiPKvml(int fd, const void* data, size_t bytes, off_t offset) {
    power_loss::DataWriteScope scope(IsData(fd));
    return __real__ZN5axiom7storage6pwriteEiPKvml(fd, data, bytes, offset);
}
